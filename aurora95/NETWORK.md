# Lagoon and network diagnostics

The driver targets an original RTL8139 PCI device (10EC 8139, function zero) with a firmware-assigned I/O BAR and bus mastering. It polls an 8 KiB receive ring and four transmit buffers from the desktop loop. The stack issues no DHCP request until a user starts a lookup, ping or page load. Use an isolated, trusted IPv4 network. This client transmits plain text.

## Getting online

Run `PING hostname` or `DNS hostname` at the command prompt. Results arrive asynchronously. Use `IPCONFIG` to inspect the assigned address, mask, gateway and resolver. A ping sends one 32-byte ICMP request at a time with a 10 ms clock resolution. The stack retries on timeouts. A firewall can silence echo requests even when DNS and HTTP work.

DHCP supplies an address by default. Expired leases are reacquired on demand, with an upper lifetime of a day. For an isolated network with no DHCP server, set a reserved address before the next request. Replace these example values with the assigned values for that network.

```
REG SET Net.IP 192.168.7.10
REG SET Net.Mask 255.255.255.0
REG SET Net.Gateway 192.168.7.1
REG SET Net.DNS 192.168.7.1
```

Gateway and DNS may be omitted for local numeric addresses. `REG SET Net.IP auto` returns to DHCP on the next request.

## Reading a site

Use Ctrl+L, enter an `http://` address, and press Enter. Click blue underlined links, use Page Up/Down or the wheel to scroll and press Escape to cancel. Back revisits one previous address. A redirect is shown as a link that requires a click. The viewer supports plain text, basic HTML, and simple chunked transfer coding. It never runs scripts. Only US ASCII is rendered faithfully.

Networking is single-request, client-only IPv4, Ethernet II, ARP, UDP DNS A queries, ICMP echo and a minimal active TCP open for port 80. One in-order TCP stream is accepted. Retransmission timers, a 30-second request budget and a 64 KiB response limit bound work. Out-of-order segments need retransmission. No TLS, HTTP authentication, cookies, compression, IP fragments, Wi-Fi, IPv6, DHCP renewal in place, address conflict detection, DNSSEC or general socket API. Many public sites require HTTPS. Prefer a local plain HTTP server with short text pages.

## Verification

`sh tests/net.sh` runs native C fixtures under address and undefined behavior sanitizers. They cover DHCP negotiation, static configuration, ARP, UDP checksums, DNS replies and compression loops, ICMP with source and checksum rejection, TCP sequencing, HTTP rendering, link clicks, timeouts across clock rollover and malformed input. Fixtures never perform hardware I/O or open sockets. Physical Ethernet transfer and public website access remain unverified.
