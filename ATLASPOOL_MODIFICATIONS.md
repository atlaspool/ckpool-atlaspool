# AtlasPool modifications to CKPool

This is AtlasPool's fork of [ckpool](https://bitbucket.org/ckolivas/ckpool/) (by Con Kolivas).
It tracks upstream master and carries a small set of changes on top.

**Base:** upstream ckpool v1.9.0 (`7b6cfe8d`).
**License:** GPLv3, unchanged from upstream.
**Marker:** every AtlasPool change is tagged with an `ATLASPOOL:` comment.
Find them all with `git grep ATLASPOOL`.

## Modifications

1. **High-difficulty port floor.** New `highdiffmin` config key (default 1000000). Vardiff
   cannot lower a client below it on high-difficulty ports (port > 4000).
2. **No hardcoded `ckpool` coinbase tag.** The coinbase signature is exactly the configured
   `btcsig`, without the upstream `ckpool` prefix.
3. **Miner user-agent per worker.** The worker's user-agent is recorded on every connection and
   written in the per-user stats files (`logs/users/`) as `useragent`.
4. **Default donation address.** The compiled-in solo-mode donation address is AtlasPool's
   (`bc1q4mtk3hsnlfhh8475krdnf4hec86ue43eckywft`). Testnet and regtest defaults are unchanged.
5. **Core v32 `submitSolution` IPC update.** Now upstream (`61e4a3a4`) and carried unchanged.
6. **IPC shutdown fix.** The Core IPC mining client no longer reconnects while bitcoind is
   shutting down (it checks that the socket and the datadir `.cookie` exist). Patch idea from
   mutatrum.
7. **Skip `getblockheader` when SV2 is off.** `build_ipc_workbase` only makes the SV2-only
   `getblockheader` call if `sv2url` or `sv2jdurl` is configured.
8. **Deferred workbase and share-table cleanup.** Cleanup of aged workbases runs off the new-block
   path. On by default; set `CKPOOL_DEFER_CLEANUP=0` (or `off`/`false`) in the environment to use
   the original inline cleanup. Includes a unit test (`test/share_table.c`).
9. **SV2 miner user-agent.** SV2 workers get `vendor[/hardware_version[/firmware]]` from
   `SetupConnection` as their user-agent (empty parts dropped, control characters and invalid
   UTF-8 replaced with `?`, max 128 bytes, `sv2` if the vendor is empty; `device_id` is never
   used). The users files and the `clients` dump also carry a new `protocol` field (`sv1`/`sv2`).

## Config keys added

| Key | Default | Meaning |
|---|---|---|
| `highdiffmin` | `1000000` | Minimum difficulty on high-difficulty ports |

Environment variable: `CKPOOL_DEFER_CLEANUP` (default on).
Environment variable: `CKPOOL_EARLYTIME=1` (default off) enables extra per-block timing log lines for diagnostics. It does not change behavior.

## Build

Same as upstream. The Cap'n Proto IPC mining client needs Cap'n Proto 1.1.0 (`capnp-rpc`).

```bash
./autogen.sh
PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:/usr/local/lib64/pkgconfig \
  ./configure --prefix=/usr/local CFLAGS='-O2 -march=armv8.2-a+crypto'
make -j$(nproc)
```

`configure` should report `IPC (mining Cap'n)...: yes`.

The `-march=armv8.2-a+crypto` value is for ARM64. It will not compile on x86-64. On x86 use
`-march=native` or `-march=x86-64-v2` instead.

## Maintenance

Keep AtlasPool edits marked `ATLASPOOL:`. To update, merge `upstream/master` into a new dated
branch.
