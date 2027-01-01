# Updating Offsets

kittenware is tied to one Roblox Android build at a time. The current target is listed in the README and in `Module/src/offsets/linux_offsets.hpp`.

The main files that need updating when Roblox changes are:

- `Module/src/offsets/linux_offsets.hpp`: target version and GNU build ID.
- `Module/src/offsets/luau_vm_offsets.hpp`: Luau VM offsets and accepted bytecode/type versions.
- `Module/port/src/core/roblox/offsets/android_rvas.hpp`: Android RVAs for functions, tables and flags.
- `Module/port/src/core/roblox/offsets/client.hpp`: version string and field offsets used by the port.
- `Module/port/src/core/roblox/offsets/fflags.hpp`: additional feature flag entries.

## How the module uses them

At startup `linux_entry.cpp` finds `libroblox.so` in memory and compares its GNU build ID with the expected one. If it does not match, the module logs the mismatch and does not start the executor. That is deliberate: running with mismatched offsets is just undefined behavior with extra steps.

When the build ID matches, `bind_rvas()` walks `kAndroidRvas` and fills each registered RVA slot with `librobloxbase + rva`. Entries set to `kUnset` are left unbound. The module then runs `kittenware_offsets_check()` to make sure the bound addresses are inside `libroblox.so`.

If you launch with `--log` or enable Logs, the module writes lines like:

```text
rva slots: 114/128 bound from android_rvas.hpp
offset check: ... non-zero, ... inside libroblox, ... outside
```

Any offsets reported as outside the module mean something is wrong and the executor will refuse to start.

## Offset helper

There is a separate helper repo for inspecting and updating offsets: <https://github.com/kittendevz/kittenware-offsets>.

It can inspect a Roblox APK or `libroblox.so`, verify the headers against the current build, and translate offsets from an old binary to a new one:

```bash
python3 -m kittenware_offsets inspect ~/.var/app/org.vinegarhq.Sober/data/sober/packages/x86_64/com.roblox.client
python3 -m kittenware_offsets verify split_config.x86_64.apk --repo .
python3 -m kittenware_offsets diff old-libroblox.so new-libroblox.so --repo .
python3 -m kittenware_offsets diff old-libroblox.so new-libroblox.so --repo . --write
```

The helper updates matched values in `android_rvas.hpp`, `luau_vm_offsets.hpp`, and the `verified` namespace in `linux_offsets.hpp`, plus the build ID and SHA-256. It also updates hardcoded `base + 0x...` offsets and Vulkan table sizes in `Module/src/platform/linux_entry.cpp`. It uses exact masked instruction patterns first, then a fuzzy instruction-similarity fallback for changed functions, and follows GOT/relocation/vtable references for data addresses. Fuzzy results are marked separately in the report; use `--show-fuzzy` to review them. Layout offsets and bytecode/type versions still need manual review. Always review unresolved and fuzzy entries, run the tests, and do a live check before releasing.

## Updating for a new Roblox build

1. Find the new `libroblox.so` from the Roblox APK or Sober packages and run the offset helper above to translate the existing offsets. Check the reported unresolved entries manually.
2. Update any remaining RVAs in `android_rvas.hpp`. Keep names exactly the same, since slots are matched by name in `bind_rvas()`.
3. Update `luau_vm_offsets.hpp`, `client.hpp` and `fflags.hpp` if the Luau VM or layouts changed, and check any unresolved offsets in `linux_entry.cpp`.
4. Run the offset test and build:

   ```bash
   ./install.sh
   ctest --test-dir build --output-on-failure
   ```

5. Launch with logs enabled and check that the build ID, RVA binding count and offset check all look correct before testing scripts.

The offset sanity test only checks basic table structure: duplicate names, suspicious RVAs and too many unset entries. It cannot verify that an RVA points at the right function. That part still needs a live test or a disassembler.
