# Security

## Reporting a vulnerability

Please do not open a public issue for a security problem. Use GitHub's private reporting instead:
**Security tab > Report a vulnerability** on this repository.

Include what you found, how to reproduce it, and the version or commit. You will get an answer as soon as
the maintainer can give one. This is a one-person project, so there is no guaranteed response time.

## What matters here

HVDA is a plugin that reads and writes files on your own computer:

- It reads other plugin instances' heartbeat files in `~/Music/HVDA/Peers` and their capture files in
  `~/Music/HVDA/Captures`. These files are treated as untrusted input: they are validated and size-limited, and a
  bad file is skipped with a logged reason.
- It writes captures, logs and a crash-recovery copy under your home folder.
- The plugin's own code opens no network connections.

Reports about malformed files crashing or hanging the plugin, or reading outside those folders, are welcome.

## Supported versions

Only the latest commit on the default branch. No releases have been published yet.
