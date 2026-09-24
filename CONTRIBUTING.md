# Contributing

Contributions are welcome through focused pull requests.

Unless explicitly stated otherwise, submitting a contribution means you have
the right to provide it and agree to license it under this project's Apache
License 2.0 with Commons Clause 1.0.

## Development checks

Build and run the complete test suite before opening a pull request:

```powershell
git clone --depth 1 --branch 26 https://github.com/teamspeak/ts3client-pluginsdk.git sdk
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Keep real-time audio callbacks bounded and fail-safe:

- do not allocate in steady-state sample processing;
- keep capture and remote-client stream state isolated;
- leave input usable when processing cannot be initialized;
- preserve the fixed 480-sample RNNoise framing and chronological delay line;
- add tests for behavior changes and benchmark changes on the audio path.

Do not commit build products, downloaded toolchains, TeamSpeak configuration
files, recordings, or other user data. Release binaries belong in GitHub
Releases rather than source commits.
