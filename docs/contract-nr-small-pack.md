# Contract: build dlssnr-small.bin from NVIDIA record payloads

Plan: `docs/nr-distill-plan.md`. Upstream tools: `third_party/DLSSNR-RDNA3/linux/package/model-tools/`
(`extract_model.sh` function `one()` is the flow to mirror; `pack_model.py`; the five `unpack_*.py`;
`descriptor.json`, `descriptor-small.json`, `model-files.txt`, `model-files-small.txt`, `model-files.sha256`).
Our tools: `tools/nr/dlssnrw1_to_inventory.py` (`read_index`, `record_payloads`, `main(src, out)`).

## 1. `tools/nr/nr_pack.py` (new)

- `write_dlssnrw1(records, path)`: `records` is a list of `(name, payload_bytes)`. Writes the exact format
  `dlssnrw1_to_inventory.read_index` reads: `b"DLSSNRW1"`, `<II count, data_start>`, then per record
  `u8 len(name) + name + <QQ offset, size>` (offset relative to data start), then the payloads back to back.
  `data_start` = 16 + index size. Names must match `[A-Za-z0-9_.-]+` and be unique (raise ValueError otherwise).
  Move the logic of the test helper `_build_dlssnrw1` (tools/nr/test_nr_tools.py) here and make the test use it.
- `build_model_pack(dlssnrw1, work, descriptor, post_record, file_list, out, verify=None, python=sys.executable)`:
  mirrors `one()` of `extract_model.sh`: `dlssnrw1_to_inventory.main(dlssnrw1, work)`, copy `descriptor` to
  `work/graph/descriptor.json`, then run with `subprocess.run(check=True)`, cwd = the model-tools folder, the same
  five unpackers with the same arguments (`unpack_swin_family.py --artifacts work --output work/unpacked --max-c 256`,
  `unpack_splitswin.py --artifacts work --output work/unpacked-splitswin`,
  `unpack_vit.py --artifacts work --output work/unpacked-vit`,
  `unpack_preblock.py work/inventory/weights/block0.layer0.layer.bin work/unpacked-preblock`,
  `unpack_postblock.py work/inventory/weights/<post_record>.bin work/unpacked-postblock`), then
  `pack_model.py --root work --list file_list --out out` plus `--verify verify` when given. Run each python script
  with `[python, "-I", script, ...]`. Unpacker stdout goes to DEVNULL; stderr passes through.
- `MODEL_TOOLS`: Path of the upstream model-tools folder, resolved from this file
  (`parents[2] / "third_party/DLSSNR-RDNA3/linux/package/model-tools"`).

## 2. `tools/nr/small_from_ht.py` (new)

- `SMALL_FROM_HT: dict[int, int]` small block -> ht block, exactly the table in `docs/nr-distill-plan.md`
  (0:0, 1:1, 2:4, 3:5, 4:8, 5:9, 6:14, 7:15, 8:22, 9:23, 10:30, 11..18:31..38, 19:39, 20:41, 21:47, 22:48, 23:55,
  24:56, 25:61, 26:62, 27:65, 28:66, 29:69, 30:70).
- `block_layers(descriptor: dict) -> dict[int, list[str]]`: block index -> its layer names in order.
- `small_records(ht: dict[str, bytes], ht_desc: dict, small_desc: dict) -> list[tuple[str, bytes]]`: for every small
  block `s` in index order and every layer `l` of it, the record `block{s}.layer{l}.layer` gets the payload of
  `block{SMALL_FROM_HT[s]}.layer{l}.layer`; then `block30.layer0.blend_scale` gets `block70.layer0.blend_scale`.
  Raise ValueError if a small block and its ht source have a different layer count, or if two layer names differ
  other than by the substring `"_shifted"` (that difference is allowed).
- CLI: `small_from_ht.py <ht DLSSNRW1> <out dir>` reads the ht records with
  `dlssnrw1_to_inventory.record_payloads`, writes `<out>/small.dlssnrw1` with `write_dlssnrw1`, then
  `build_model_pack(<out>/small.dlssnrw1, <out>/work, descriptor-small.json, "block30.layer0.layer",
  model-files-small.txt, <out>/dlssnr-small.bin)`. Prints one line: `small pack: <out>/dlssnr-small.bin (<n> records)`.

## 3. Tests (append to `tools/nr/test_nr_tools.py`, plain asserts, add to the `__main__` list)

- `test_write_dlssnrw1`: records written and read back with `read_index`/`record_payloads` equal the input;
  duplicate or unsafe names raise ValueError.
- `test_small_records`: tiny fake descriptors (`{"blocks": [{"index": i, "layers": [{"name": ...}]}]}`) covering
  every key of `SMALL_FROM_HT` with one layer each (ht with 71 blocks), plus fake payloads `b"ht%d" % block`; the
  result maps names and payloads per the table, keeps `blend_scale` last, accepts a `_shifted` name difference and
  rejects any other name difference and a layer-count mismatch.
- No test may need the real weights, the GPU or network access.

## Not allowed

No edits under `third_party/`. Do not run git, builds or installs. Do not touch other files.
