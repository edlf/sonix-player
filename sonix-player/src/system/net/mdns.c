#include "mdns.h"

#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// The group and port every mDNS responder on the network listens on.
#define MDNS_GROUP "224.0.0.251"
#define MDNS_PORT 5353

// RFC 6762 recommends 120 seconds for the records that name a host.
#define MDNS_TTL 120

// Everything published, said again unasked this often. A phone that missed the
// answer to its own question still finds the player within this time.
#define MDNS_ANNOUNCE_MS 30000

// 1500 is one Ethernet frame: nothing that arrives can be truncated, and
// everything this responder has to say fits with room to spare.
#define MDNS_BUF 1500

#define DNS_TYPE_A 1
#define DNS_TYPE_PTR 12
#define DNS_TYPE_TXT 16
#define DNS_TYPE_SRV 33
#define DNS_TYPE_ANY 255
#define DNS_CLASS_IN 1
// Set on a record whose owner is the only one allowed to publish it: tells
// everyone else's cache to drop what it had for that name. Not on PTR, which
// many responders share.
#define DNS_CACHE_FLUSH 0x8000
// Set by a querier that wants the answer sent straight back to it rather than
// to the whole group.
#define DNS_UNICAST_RESPONSE 0x8000

#define SERVICES_LIST "_services._dns-sd._udp.local"

#define MAX_HOSTS 4
#define MAX_SERVICES 4

typedef struct {
	char name[80]; // "sonix-transfer.local"; empty when the slot is free
} host_t;

typedef struct {
	char type[80];	   // "_sonixlink._tcp.local"; empty when the slot is free
	char instance[192]; // "HiBy R1._sonixlink._tcp.local"
	char host[80];	   // "HiBy R1.local"
	uint16_t port;
	char txt[128];
} service_t;

typedef struct {
	host_t hosts[MAX_HOSTS];
	service_t services[MAX_SERVICES];
} table_t;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static table_t table;		// under `lock`
static unsigned generation; // under `lock`: bumped on every change
static bool running;		// under `lock`: the thread is up

// ---------------------------------------------------------------------------
// the local address
// ---------------------------------------------------------------------------

// The IPv4 of the wireless interface, or 0. Asked of the kernel rather than of
// wifi.c: this has to be right at the moment a packet is answered, and a cached
// value from another module's worker is one DHCP renewal away from being a lie.
static uint32_t local_address(void) {
	static const char *const interfaces[] = {"wlan0", "wlan1", "eth0"};

	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		return 0;
	}

	uint32_t address = 0;
	for (unsigned i = 0; i < sizeof(interfaces) / sizeof(interfaces[0]) && !address; i++) {
		struct ifreq req;
		memset(&req, 0, sizeof(req));
		snprintf(req.ifr_name, sizeof(req.ifr_name), "%s", interfaces[i]);

		if (ioctl(fd, SIOCGIFADDR, &req) == 0) {
			struct sockaddr_in *in = (struct sockaddr_in *)&req.ifr_addr;
			address = in->sin_addr.s_addr;
		}
	}

	close(fd);
	return address;
}

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000));
}

// ---------------------------------------------------------------------------
// reading a query
// ---------------------------------------------------------------------------

// Walks a name in `buf` starting at `at`, writing the dotted form into `out`.
// Returns the offset just past the name, or -1.
//
// Compression pointers have to be followed even here: a question is not
// supposed to use one, but "not supposed to" is not a guarantee about what
// arrives on a socket. `budget` stops a pointer loop from spinning forever.
static int read_name(const uint8_t *buf, int len, int at, char *out, int out_size) {
	int written = 0;
	int budget = 32;
	int after = -1;

	out[0] = '\0';

	while (at >= 0 && at < len) {
		uint8_t label = buf[at];

		if (label == 0) {
			return after >= 0 ? after : at + 1;
		}

		if ((label & 0xC0) == 0xC0) { // compression pointer
			if (at + 1 >= len || --budget <= 0) {
				return -1;
			}
			if (after < 0) {
				after = at + 2; // the name ends here, wherever the pointer goes
			}
			at = ((label & 0x3F) << 8) | buf[at + 1];
			continue;
		}

		if ((label & 0xC0) != 0) {
			return -1; // reserved label type
		}
		if (at + 1 + label > len) {
			return -1;
		}

		if (written && written + 1 < out_size) {
			out[written++] = '.';
		}
		for (int i = 0; i < label && written + 1 < out_size; i++) {
			out[written++] = (char)buf[at + 1 + i];
		}
		out[written] = '\0';
		at += 1 + label;
	}

	return -1;
}

static uint16_t get16(const uint8_t *buf, int at) { return (uint16_t)((buf[at] << 8) | buf[at + 1]); }

// ---------------------------------------------------------------------------
// writing an answer
// ---------------------------------------------------------------------------

// A packet being written. `at` goes to -1 at the first thing that does not
// fit, and everything after that is a no-op: the caller checks once, at the
// end, instead of after every field.
typedef struct {
	uint8_t *buf;
	int size;
	int at;
	int answers;
} packet_t;

static void put16(packet_t *p, uint16_t value) {
	if (p->at < 0 || p->at + 2 > p->size) {
		p->at = -1;
		return;
	}
	p->buf[p->at++] = (uint8_t)(value >> 8);
	p->buf[p->at++] = (uint8_t)(value & 0xFF);
}

static void put32(packet_t *p, uint32_t value) {
	put16(p, (uint16_t)(value >> 16));
	put16(p, (uint16_t)(value & 0xFFFF));
}

static void put_bytes(packet_t *p, const void *data, int length) {
	if (p->at < 0 || length < 0 || p->at + length > p->size) {
		p->at = -1;
		return;
	}
	memcpy(p->buf + p->at, data, (size_t)length);
	p->at += length;
}

// A dotted name as length-prefixed labels and a zero. No compression -- the
// saving would be a few dozen bytes on a packet nothing is counting.
static void put_name(packet_t *p, const char *name) {
	const char *part = name;
	while (*part && p->at >= 0) {
		const char *dot = strchr(part, '.');
		int length = dot ? (int)(dot - part) : (int)strlen(part);
		if (length <= 0 || length > 63) {
			p->at = -1;
			return;
		}
		uint8_t prefix = (uint8_t)length;
		put_bytes(p, &prefix, 1);
		put_bytes(p, part, length);
		part = dot ? dot + 1 : part + length;
	}
	uint8_t zero = 0;
	put_bytes(p, &zero, 1);
}

// The start of a record, up to and including a placeholder for its data
// length, whose offset is returned for record_end().
static int record_begin(packet_t *p, const char *name, uint16_t type, bool unique) {
	put_name(p, name);
	put16(p, type);
	put16(p, (uint16_t)(DNS_CLASS_IN | (unique ? DNS_CACHE_FLUSH : 0)));
	put32(p, MDNS_TTL);
	int length_at = p->at;
	put16(p, 0);
	return length_at;
}

static void record_end(packet_t *p, int length_at) {
	if (p->at < 0 || length_at < 0) {
		p->at = -1;
		return;
	}
	uint16_t length = (uint16_t)(p->at - length_at - 2);
	p->buf[length_at] = (uint8_t)(length >> 8);
	p->buf[length_at + 1] = (uint8_t)(length & 0xFF);
	p->answers++;
}

static void put_a(packet_t *p, const char *name, uint32_t address) {
	int length_at = record_begin(p, name, DNS_TYPE_A, true);
	put_bytes(p, &address, 4); // already network order, straight from the ioctl
	record_end(p, length_at);
}

static void put_ptr(packet_t *p, const char *name, const char *target) {
	int length_at = record_begin(p, name, DNS_TYPE_PTR, false);
	put_name(p, target);
	record_end(p, length_at);
}

static void put_service(packet_t *p, const service_t *s) {
	put_ptr(p, s->type, s->instance);

	int length_at = record_begin(p, s->instance, DNS_TYPE_SRV, true);
	put16(p, 0); // priority
	put16(p, 0); // weight
	put16(p, s->port);
	put_name(p, s->host);
	record_end(p, length_at);

	// A TXT record is never empty: no strings is one zero-length string.
	length_at = record_begin(p, s->instance, DNS_TYPE_TXT, true);
	uint8_t length = (uint8_t)strlen(s->txt);
	put_bytes(p, &length, 1);
	put_bytes(p, s->txt, length);
	record_end(p, length_at);
}

// What one packet says: a bit per host and per service.
typedef struct {
	unsigned hosts;
	unsigned services;
	bool services_list; // the PTRs from _services._dns-sd._udp to each type
} selection_t;

static int host_index(const table_t *t, const char *name) {
	for (int i = 0; i < MAX_HOSTS; i++) {
		if (t->hosts[i].name[0] && strcasecmp(t->hosts[i].name, name) == 0) {
			return i;
		}
	}
	return -1;
}

// The packet for a selection: the records in the answer section, as one
// response. `id` is the query's for a unicast reply, 0 otherwise. Returns its
// length, or 0 when there is nothing to say.
static int build_packet(const table_t *t, const selection_t *sel, uint32_t address, uint16_t id, uint8_t *out,
						int size) {
	packet_t p = {.buf = out, .size = size, .at = 0, .answers = 0};
	put16(&p, id);
	put16(&p, 0x8400); // response, authoritative
	put16(&p, 0);	   // no questions echoed back
	put16(&p, 0);	   // answers: filled in below
	put16(&p, 0);	   // no authority records
	put16(&p, 0);	   // no additional records

	unsigned hosts = sel->hosts;
	for (int i = 0; i < MAX_SERVICES; i++) {
		const service_t *s = &t->services[i];
		if (!s->type[0]) {
			continue;
		}
		if (sel->services_list) {
			put_ptr(&p, SERVICES_LIST, s->type);
		}
		if (sel->services & (1u << i)) {
			put_service(&p, s);
			// The host the SRV names, in the same packet, so a resolver needs
			// no second round trip.
			int h = host_index(t, s->host);
			if (h >= 0) {
				hosts |= 1u << h;
			}
		}
	}
	for (int i = 0; i < MAX_HOSTS; i++) {
		if ((hosts & (1u << i)) && t->hosts[i].name[0]) {
			put_a(&p, t->hosts[i].name, address);
		}
	}

	if (p.at < 0 || p.answers == 0) {
		return 0;
	}
	out[6] = (uint8_t)(p.answers >> 8);
	out[7] = (uint8_t)(p.answers & 0xFF);
	return p.at;
}

// Everything in the table, for announcing.
static selection_t select_all(const table_t *t) {
	selection_t sel = {0, 0, false};
	for (int i = 0; i < MAX_HOSTS; i++) {
		if (t->hosts[i].name[0]) {
			sel.hosts |= 1u << i;
		}
	}
	for (int i = 0; i < MAX_SERVICES; i++) {
		if (t->services[i].type[0]) {
			sel.services |= 1u << i;
			sel.services_list = true;
		}
	}
	return sel;
}

// What a query asks of this responder. False when nothing.
static bool select_for_query(const table_t *t, const uint8_t *in, int len, selection_t *sel, bool *unicast) {
	memset(sel, 0, sizeof(*sel));
	*unicast = false;

	if (len < 12 || (get16(in, 2) & 0x8000)) {
		return false; // too short, or a response rather than a question
	}

	int questions = get16(in, 4);
	int at = 12;
	bool any = false;
	bool all_unicast = true;

	for (int q = 0; q < questions; q++) {
		char asked[256];
		at = read_name(in, len, at, asked, sizeof(asked));
		if (at < 0 || at + 4 > len) {
			break;
		}
		uint16_t qtype = get16(in, at);
		uint16_t qclass = get16(in, at + 2);
		at += 4;

		if ((qclass & 0x7FFF) != DNS_CLASS_IN) {
			continue;
		}
		bool matched = false;

		if (qtype == DNS_TYPE_A || qtype == DNS_TYPE_ANY) {
			int h = host_index(t, asked);
			if (h >= 0) {
				sel->hosts |= 1u << h;
				matched = true;
			}
		}
		// A service is answered whole whatever record of it is asked for: the
		// type (PTR), the instance (SRV, TXT), or the list of all types.
		for (int i = 0; i < MAX_SERVICES; i++) {
			const service_t *s = &t->services[i];
			if (!s->type[0]) {
				continue;
			}
			if (strcasecmp(asked, s->type) == 0 || strcasecmp(asked, s->instance) == 0) {
				sel->services |= 1u << i;
				matched = true;
			} else if (strcasecmp(asked, SERVICES_LIST) == 0) {
				sel->services |= 1u << i;
				sel->services_list = true;
				matched = true;
			}
		}

		if (matched) {
			any = true;
			all_unicast = all_unicast && (qclass & DNS_UNICAST_RESPONSE);
		}
	}

	*unicast = any && all_unicast;
	return any;
}

// ---------------------------------------------------------------------------
// the socket
// ---------------------------------------------------------------------------

static int open_socket(uint32_t address) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		perror("mdns: socket");
		return -1;
	}

	int on = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#ifdef SO_REUSEPORT
	// Every responder on the machine shares 5353. Without this, starting this
	// one while shairport's is up would simply fail to bind.
	setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
#endif

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(MDNS_PORT);

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		printf("mdns: cannot bind :%d: %s\n", MDNS_PORT, strerror(errno));
		close(fd);
		return -1;
	}

	// Join on this interface's address, not on INADDR_ANY: letting the kernel
	// choose the interface is how a responder ends up listening on the wrong
	// one.
	struct ip_mreq group;
	memset(&group, 0, sizeof(group));
	group.imr_multiaddr.s_addr = inet_addr(MDNS_GROUP);
	group.imr_interface.s_addr = address;

	if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group)) != 0) {
		printf("mdns: cannot join " MDNS_GROUP ": %s\n", strerror(errno));
		close(fd);
		return -1;
	}

	// 255 is what RFC 6762 requires, so a responder behind a router that
	// decrements is still heard on its own link.
	unsigned char ttl = 255;
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));

	struct in_addr out_if;
	out_if.s_addr = address;
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &out_if, sizeof(out_if));

	return fd;
}

static void send_to_group(int fd, const uint8_t *packet, int length) {
	struct sockaddr_in to;
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_addr.s_addr = inet_addr(MDNS_GROUP);
	to.sin_port = htons(MDNS_PORT);

	sendto(fd, packet, (size_t)length, 0, (struct sockaddr *)&to, sizeof(to));
}

static void announce(int fd, const table_t *t, uint32_t address) {
	selection_t sel = select_all(t);
	uint8_t packet[MDNS_BUF];
	int length = build_packet(t, &sel, address, 0, packet, sizeof(packet));
	if (length > 0) {
		send_to_group(fd, packet, length);
	}
}

// ---------------------------------------------------------------------------
// the thread
// ---------------------------------------------------------------------------

static bool table_empty(const table_t *t) {
	for (int i = 0; i < MAX_HOSTS; i++) {
		if (t->hosts[i].name[0]) {
			return false;
		}
	}
	for (int i = 0; i < MAX_SERVICES; i++) {
		if (t->services[i].type[0]) {
			return false;
		}
	}
	return true;
}

static void log_table(const table_t *t, uint32_t address) {
	char shown[INET_ADDRSTRLEN] = "?";
	inet_ntop(AF_INET, &address, shown, sizeof(shown));
	for (int i = 0; i < MAX_HOSTS; i++) {
		if (t->hosts[i].name[0]) {
			printf("mdns: answering for %s at %s\n", t->hosts[i].name, shown);
		}
	}
	for (int i = 0; i < MAX_SERVICES; i++) {
		if (t->services[i].type[0]) {
			printf("mdns: publishing \"%s\" on %s:%u\n", t->services[i].instance, t->services[i].host,
				   (unsigned)t->services[i].port);
		}
	}
}

static void *mdns_thread(void *unused) {
	(void)unused;

	int fd = -1;
	uint32_t bound_address = 0;
	unsigned seen_generation = 0;
	uint32_t last_announce = 0;
	table_t t;

	for (;;) {
		// A copy of the table for this pass: the lock is never held across a
		// socket call. Nothing left in it: the thread ends, under the lock, so
		// a publish racing with this either lands before (and the thread goes
		// on) or sees `running` false and starts a new one.
		pthread_mutex_lock(&lock);
		if (table_empty(&table)) {
			running = false;
			pthread_mutex_unlock(&lock);
			break;
		}
		t = table;
		unsigned current_generation = generation;
		pthread_mutex_unlock(&lock);

		uint32_t address = local_address();

		// No address yet, or it moved: start again on the new one. A responder
		// answering with an address it no longer has is worse than one that
		// says nothing.
		if (address == 0) {
			if (fd >= 0) {
				close(fd);
				fd = -1;
				bound_address = 0;
			}
			usleep(500 * 1000);
			continue;
		}

		if (fd < 0 || address != bound_address) {
			if (fd >= 0) {
				close(fd);
			}
			fd = open_socket(address);
			if (fd < 0) {
				usleep(1000 * 1000);
				continue;
			}
			bound_address = address;
			seen_generation = current_generation - 1; // announce below, twice
		}

		// Said before being asked, on joining and on every change: a browser
		// that already had the page open when the address changed, or a phone
		// already looking, picks it up without waiting for a timeout. Twice the
		// first time, as RFC 6762 asks, in case one is lost.
		if (current_generation != seen_generation) {
			log_table(&t, address);
			announce(fd, &t, address);
			usleep(150 * 1000);
			announce(fd, &t, address);
			seen_generation = current_generation;
			last_announce = now_ms();
		} else if ((uint32_t)(now_ms() - last_announce) >= MDNS_ANNOUNCE_MS) {
			announce(fd, &t, address);
			last_announce = now_ms();
		}

		struct pollfd waiting = {.fd = fd, .events = POLLIN, .revents = 0};
		if (poll(&waiting, 1, 1000) <= 0) {
			continue; // timeout, or a signal: go round and re-check
		}

		uint8_t in[MDNS_BUF];
		struct sockaddr_in from;
		socklen_t from_len = sizeof(from);
		ssize_t got = recvfrom(fd, in, sizeof(in), 0, (struct sockaddr *)&from, &from_len);
		if (got <= 0) {
			continue;
		}

		selection_t sel;
		bool unicast = false;
		if (!select_for_query(&t, in, (int)got, &sel, &unicast)) {
			continue;
		}
		// A query from any port but 5353 is a one-shot lookup (RFC 6762 6.7,
		// "legacy unicast"): the asker is not in the group and only hears a
		// reply sent back to it.
		if (ntohs(from.sin_port) != MDNS_PORT) {
			unicast = true;
		}
		uint8_t out[MDNS_BUF];
		int length = build_packet(&t, &sel, address, unicast ? get16(in, 0) : 0, out, sizeof(out));
		if (length <= 0) {
			continue;
		}
		if (unicast) {
			sendto(fd, out, (size_t)length, 0, (struct sockaddr *)&from, from_len);
		} else {
			send_to_group(fd, out, length);
		}
	}

	if (fd >= 0) {
		close(fd);
	}
	printf("mdns: nothing left to publish, stopped\n");
	return NULL;
}

// Called with `lock` held, after a change: counts it, and starts the thread if
// it is not up.
static bool changed_locked(void) {
	generation++;
	if (running || table_empty(&table)) {
		return true;
	}
	pthread_t thread;
	if (pthread_create(&thread, NULL, mdns_thread, NULL) != 0) {
		perror("mdns: pthread_create");
		return false;
	}
	pthread_detach(thread);
	running = true;
	return true;
}

// ---------------------------------------------------------------------------
// public
// ---------------------------------------------------------------------------

bool mdns_publish_host(const char *label) {
	if (!label || !label[0] || strchr(label, '.') || strlen(label) > 63) {
		return false;
	}
	char name[sizeof(table.hosts[0].name)];
	snprintf(name, sizeof(name), "%s.local", label);

	pthread_mutex_lock(&lock);
	bool ok = true;
	if (host_index(&table, name) < 0) {
		ok = false;
		for (int i = 0; i < MAX_HOSTS; i++) {
			if (!table.hosts[i].name[0]) {
				snprintf(table.hosts[i].name, sizeof(table.hosts[i].name), "%s", name);
				ok = changed_locked();
				break;
			}
		}
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

void mdns_unpublish_host(const char *label) {
	if (!label) {
		return;
	}
	char name[sizeof(table.hosts[0].name)];
	snprintf(name, sizeof(name), "%s.local", label);

	pthread_mutex_lock(&lock);
	int i = host_index(&table, name);
	if (i >= 0) {
		table.hosts[i].name[0] = '\0';
		changed_locked();
	}
	pthread_mutex_unlock(&lock);
}

bool mdns_host_published(const char *label) {
	if (!label) {
		return false;
	}
	char name[sizeof(table.hosts[0].name)];
	snprintf(name, sizeof(name), "%s.local", label);

	pthread_mutex_lock(&lock);
	bool published = running && host_index(&table, name) >= 0;
	pthread_mutex_unlock(&lock);
	return published;
}

static int service_index(const char *type_full) {
	for (int i = 0; i < MAX_SERVICES; i++) {
		if (table.services[i].type[0] && strcasecmp(table.services[i].type, type_full) == 0) {
			return i;
		}
	}
	return -1;
}

bool mdns_publish_service(const char *type, const char *instance, const char *host_label, uint16_t port,
						  const char *txt) {
	if (!type || !type[0] || !instance || !instance[0] || strchr(instance, '.') || strlen(instance) > 63 ||
		!host_label || !host_label[0]) {
		return false;
	}
	service_t s;
	memset(&s, 0, sizeof(s));
	snprintf(s.type, sizeof(s.type), "%s.local", type);
	snprintf(s.instance, sizeof(s.instance), "%s.%s", instance, s.type);
	snprintf(s.host, sizeof(s.host), "%s.local", host_label);
	snprintf(s.txt, sizeof(s.txt), "%s", txt ? txt : "");
	s.port = port;

	pthread_mutex_lock(&lock);
	int i = service_index(s.type);
	for (int j = 0; j < MAX_SERVICES && i < 0; j++) {
		if (!table.services[j].type[0]) {
			i = j;
		}
	}
	bool ok = false;
	if (i >= 0) {
		if (memcmp(&table.services[i], &s, sizeof(s)) == 0) {
			ok = true; // the same again: nothing to announce
		} else {
			table.services[i] = s;
			ok = changed_locked();
		}
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

void mdns_unpublish_service(const char *type) {
	if (!type) {
		return;
	}
	char type_full[sizeof(table.services[0].type)];
	snprintf(type_full, sizeof(type_full), "%s.local", type);

	pthread_mutex_lock(&lock);
	int i = service_index(type_full);
	if (i >= 0) {
		memset(&table.services[i], 0, sizeof(table.services[i]));
		changed_locked();
	}
	pthread_mutex_unlock(&lock);
}
