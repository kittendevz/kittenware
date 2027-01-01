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

## Updating for a new Roblox build

1. Find the new `libroblox.so` build ID from the Roblox APK or Sober logs and update `linux_offsets.hpp`.
2. Open the new `libroblox.so` in your reverse engineering tool of choice and find the functions and tables listed in `android_rvas.hpp`.
3. Update the RVAs in `android_rvas.hpp`. Keep names exactly the same, since slots are matched by name in `bind_rvas()`.
4. Update `luau_vm_offsets.hpp`, `client.hpp` and `fflags.hpp` if the Luau VM or object layouts changed.
5. Run the offset test and build:

   ```bash
   ./install.sh
   ctest --test-dir build --output-on-failure
   ```

6. Launch with logs enabled and check that the build ID, RVA binding count and offset check all look correct before testing scripts.

The offset sanity test only checks basic table structure: duplicate names, suspicious RVAs and too many unset entries. It cannot verify that an RVA points at the right function. That part still needs a live test or a disassembler.
