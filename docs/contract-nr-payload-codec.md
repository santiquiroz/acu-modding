# Contract: payload codec (dlssnr-pytorch tensors back to NVIDIA record payloads)

Plan: `docs/nr-distill-plan.md`. `third_party/dlssnr-pytorch/dlssnr/extract.py` splits one NVIDIA record payload into
named flat-uint8 tensors: `unpack_record(block, layer, payload: np.ndarray) -> dict[str, np.ndarray]`, driven by
`LAYOUTS` (payload size -> (family, `_Layout`)), `_Layout.parts` (read the `_Layout` class and its `matrix`, `raw`,
`special` builders and every `part.kind`), `unswizzle_matrix`, `unpack_qkv3`, `unpack_proj16`, and the 2-byte
attention `scale` special case (`ATTENTION_SCALE_SIZE`). We need the exact inverse.

## `tools/nr/distill/payload_codec.py` (new; create `tools/nr/distill/` with an empty `__init__.py`)

Import dlssnr from the vendored tree: `sys.path.insert(0, str(Path(__file__).resolve().parents[3] /
"third_party/dlssnr-pytorch"))`, then `from dlssnr import extract`.

- `swizzle_matrix(matrix: np.ndarray, inner: int) -> np.ndarray`: inverse of `extract.unswizzle_matrix` (row-major
  `[rows, cols]` uint8 -> the packed flat bytes), so that `unswizzle_matrix(swizzle_matrix(m, inner), 0, rows, cols,
  inner) == m`.
- `pack_qkv3(q, k, v) -> np.ndarray`: inverse of `extract.unpack_qkv3` (three `[1024, 1024]` uint8 matrices -> the
  interleaved 3*1024*1024 bytes).
- `pack_proj16(raw: np.ndarray) -> np.ndarray`: inverse of `extract.unpack_proj16`.
- `pack_record(block: int, layer: int, tensors: dict[str, np.ndarray], size: int) -> bytes`: inverse of
  `unpack_record` for a payload of `size` bytes: picks the layout with `extract.LAYOUTS[size]` (or the 2-byte
  `scale` case), walks `layout.parts` in order and appends each part's bytes, applying the inverse transform of
  whatever `unpack_record` applied to that part kind. Raise ValueError on a missing tensor, a tensor of the wrong byte
  count, or an unknown size. The result must have exactly `size` bytes.
- `pack_weights(weights, records: list[tuple[str, int]]) -> list[tuple[str, bytes]]`: for each `(name, size)` with
  name `block{B}.layer{L}.layer` (or `block{B}.layer{L}.blend_scale`), gather `weights.tensors` entries with prefix
  `block{B}.layer{L}.` and call `pack_record`; how `blend_scale` is stored by extraction decides its handling (read
  `extract.py` `_unpack_all` / `extract` for it).
- `unpack_payloads(records: list[tuple[str, bytes]]) -> dlssnr.weights.Weights`: build a `Weights` the way
  `extract._unpack_all` does, but from DLSSNRW1 record payloads (as returned by
  `tools/nr/dlssnrw1_to_inventory.record_payloads`) instead of a DLL. Set metadata `network` to `"ht"` when
  there are 71 blocks and `"small"` when there are 31.

## Tests: `tools/nr/distill/test_payload_codec.py` (plain asserts, runnable as a script, prints OK)

- For every layout in `extract.LAYOUTS`: a random payload of that size with no e4m3 NaN codes in the e4m3 parts
  (mask the byte so `(b & 0x7F) != 0x7F`), `pack_record(unpack_record(p)) == p` byte for byte. Seed the RNG.
- The 2-byte scale payload round trips.
- `swizzle_matrix`, `pack_qkv3`, `pack_proj16` invert their counterparts on random data.
- An optional real-data check behind a command line argument: `test_payload_codec.py <DLSSNRW1 file>` round trips
  every record of that file and prints the count. (The orchestrator runs it on the real weights; your tests must
  pass without it.)

## Not allowed

No edits under `third_party/`. Do not run git, builds or installs. Only the files named above.
