#ifndef MDNS_H
#define MDNS_H

#include <stdbool.h>
#include <stdint.h>

// The player's one multicast-DNS responder: one thread, one socket on 5353,
// answering for whatever the rest of the player has published.
//
//   hosts      "<label>.local" -> this device's address (an A record). The Wi-Fi
//              transfer page publishes "sonix-transfer", so a browser reaches
//              it as http://sonix-transfer.local.
//   services   DNS-SD: the service type points at an instance (PTR), and the
//              instance says where it is (SRV) and carries a TXT record.
//              SonixLink publishes "_sonixlink._tcp", which is how the phone
//              app finds the player.
//
// Why it is here at all: the firmware has no mDNS responder. There is one
// statically linked inside shairport (tinysvcmdns, for AirPlay's _raop._tcp)
// but nothing that can be told to publish another name, and no avahi. The
// socket is shared with that one (SO_REUSEPORT).
//
// What resolves .local names, and what does not:
//
//   macOS, iOS            built in
//   Windows 10 1803+      built in
//   Linux desktops        with avahi-daemon + nss-mdns, which most have
//   Android browsers      no -- Chrome and Firefox on Android do not resolve
//                         .local at all (apps can, through NsdManager)
//
// That last line is why the player's screen shows the transfer page's address
// as well as its name.
//
// Deliberately not implemented: IPv6, and the conflict probing RFC 6762 asks
// for before claiming a name. Probing matters only if something else on the
// network has already taken the name; for two players with the same device
// name, the worst case is a phone listing both under it.
//
// The thread starts with the first thing published and ends when the last one
// is withdrawn. It notices when the Wi-Fi address changes and re-joins the
// group; everything published is announced on joining, on every change, and
// every 30 seconds.

// Answers "<label>.local" with this device's IPv4 address. `label` is a single
// DNS label (no dots), at most 63 bytes. Publishing the same label twice is a
// no-op. False when the table is full or the responder cannot start.
bool mdns_publish_host(const char *label);
void mdns_unpublish_host(const char *label);

// True while `label` is published and the responder is up.
bool mdns_host_published(const char *label);

// Publishes the instance "<instance>.<type>.local" of the service `type`
// ("_sonixlink._tcp"), on `port`, at "<host_label>.local" -- which has to be
// published with mdns_publish_host() for its A record to be answered. `txt` is
// one "key=value" string, or NULL for an empty TXT record. Publishing a type
// again replaces its instance.
bool mdns_publish_service(const char *type, const char *instance, const char *host_label, uint16_t port,
						  const char *txt);
void mdns_unpublish_service(const char *type);

#endif /* MDNS_H */
