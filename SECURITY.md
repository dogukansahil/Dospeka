# Security policy

Dospeka runs a small server on your local network, so crashes, memory errors and anything a device on the network could do beyond listening are treated as security issues.

## What Dospeka does to stay safe

- It serves only the page (`/`), its icon (`/icon.png`) and the sound stream (`/ws`). Nothing on the PC can be read, changed or controlled through it.
- It never connects anywhere on its own: no telemetry, no update checks, no downloads.
- Requests are limited to 8 KB of headers, messages from listening devices to 4 KB, and at most 32 devices listen at once. A connection that has not finished its handshake within 10 seconds, or has been silent for 45 seconds, is closed.
- The page loads nothing from other servers and carries a strict Content Security Policy.
- The parsers in `src/core/` are tested on every build, also under AddressSanitizer and ThreadSanitizer during development.

The stream itself is not encrypted: anyone on the same network who opens the address can listen. Use Dospeka on networks you trust.

## Reporting a vulnerability

Please do not open a public issue. Use GitHub's private vulnerability reporting on this repository (*Security > Report a vulnerability*) and describe how to reproduce the problem. You can expect a first answer within a week.
