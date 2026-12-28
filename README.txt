# DIYBase 4.0.0 Auto — native source review

This is a candidate source snapshot for the DIYBaseSlots native module, collected from the local Phase400K tree. A byte-for-byte match against the DLL in the quarantined archive has not been verified.
Contents: Phase400K/Native contains the module's C source, headers and wrapper. Runtime/Native contains the shared Lua build script. Phase81/vendor/minhook contains the referenced MinHook sources.
Build procedure (not yet verified): Use Python 3.12 or newer and Zig on PATH. The script targets x86_64-windows-gnu. In Phase400K/Native/build.py, replace the hard-coded MinHook paths with the corresponding files under Phase81/vendor/minhook, keeping this directory layout.
From the snapshot root run: python Phase400K/Native/build.py --output DIYBaseSlots.dll. The shared script downloads Lua 5.4.7 from lua.org and verifies its SHA-256. Alternatively supply --lua-archive; use --zig to specify the Zig executable.
The Auto archive also contains a carried-forward Win64/UE4SS payload. Its exact versions and source provenance remain unconfirmed;; these notes do not establish a reproducible build for the complete archive.