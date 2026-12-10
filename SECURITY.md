# Security policy

Mullion boots on real machines, joins real networks and updates itself
from the internet, so a security problem in it can matter to the people
running it. Thank you for reporting one.

## Reporting a vulnerability

**Please report it privately**, through GitHub's private vulnerability
reporting: the **Report a vulnerability** button on this repository's
[Security tab](https://github.com/MullionOS/mullion/security). Please do not
open a public issue for it.

A useful report says which build you saw it on - the release in Control
Panel's Updates applet, or on a test or dev build the build number in the
bottom right-hand corner of the desktop - what an attacker would need, and
how to reproduce it. A proof of concept is welcome but not required.

This is one person's project, worked on as time allows. A report is read and
answered as soon as it can be, a fix goes out on the `dev` channel first and
then in a release, and the report is credited in the release notes unless you
would rather it was not.

## What is in scope

The parts of Mullion that stand between a machine and somebody else:

- **The updater**: anything that makes a machine install a release that was
  not signed with the project's release key, or a test or dev build on a
  machine that did not choose that channel (`src/kernel/update.c`,
  `src/kernel/ed25519.c`, `src/kernel/ab.c`).
- **TLS and certificate checking**: a connection accepted to the wrong
  server, or a chain believed that should not be (`src/kernel/tls.c`,
  `src/kernel/x509.c`).
- **The password list**: anything that reads saved Wi-Fi keys without the
  logon password (`src/kernel/pwl.c`).
- **The network stack**: a packet from the network that crashes the kernel
  or reads its memory (`net.c`, `tcp.c`, `dhcp.c`, `dns.c`, `mdns.c`,
  `src/wifi`).
- **Files from outside**: a font, image, PDF, help file, disk image or
  program file that crashes the kernel or reads its memory when it is opened.
- **Disks**: anything that writes to a volume Mullion did not create without
  the boot line's `rw=all`.
- **Error reports**: private information a report keeps after it has been
  scrubbed (`src/kernel/errrep.c`).

## What is not

- **Win16 and DOS programs are not isolated from each other.** That is how
  Windows 3.1 worked and it is what makes them run; a 16-bit program can
  reach another's memory by design. A 16-bit or DOS program that can take
  over the *kernel*, though, is in scope.
- Anything that needs physical access to a machine that is already unlocked,
  or a change to the boot menu.
- The demonstration ISOs and test builds a builder makes for themselves.

## Supported versions

The latest release, and the `dev` branch. Fixes are not backported to older
releases: a machine set to install updates moves to the fixed release by
itself.
