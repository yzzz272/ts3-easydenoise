# Third-Party Notices

This project contains third-party source and interface files that are not
covered by the Apache License 2.0 with Commons Clause 1.0 applied to the
original TS3 EasyDeNoise code.

## RNNoise

RNNoise source is vendored under `third_party/rnnoise/`.

- Upstream: <https://gitlab.xiph.org/xiph/rnnoise>
- Copyright (c) 2017 Mozilla
- Copyright (c) 2007-2017 Jean-Marc Valin
- Copyright (c) 2005-2017 Xiph.Org Foundation
- Copyright (c) 2003-2004 Mark Borgerding
- License: 3-clause BSD-style license

The complete RNNoise license text is retained in
[`third_party/rnnoise/COPYING`](third_party/rnnoise/COPYING).

## TeamSpeak 3 Client Plugin SDK

The API 26 interface headers required to build originate from the official
[TeamSpeak 3 Client Plugin SDK](https://github.com/teamspeak/ts3client-pluginsdk)
and must be obtained separately. They are not included or redistributed in
this repository.
TeamSpeak identifies that repository and its contents as:

> Copyright (c) TeamSpeak Systems GmbH. All rights reserved.

Those headers are used only to compile a TeamSpeak 3 Client plugin and are not
relicensed by this project. Use of the SDK and TeamSpeak software remains
subject to TeamSpeak's applicable terms. TeamSpeak and its related marks are
the property of their respective owner; this project is not endorsed by or
affiliated with TeamSpeak Systems GmbH.

## Development Reference Material

The local `external/` directory contains an upstream project snapshot used
only as development reference. It does not participate in the build and is
excluded from this repository.
