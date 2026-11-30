"""Build the small network pack from ht record payloads."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # run with python -I, which drops the script folder

import dlssnrw1_to_inventory
from nr_pack import MODEL_TOOLS, build_model_pack, write_dlssnrw1

SMALL_FROM_HT = {
    0: 0,
    1: 1,
    2: 4,
    3: 5,
    4: 8,
    5: 9,
    6: 14,
    7: 15,
    8: 22,
    9: 23,
    10: 30,
    11: 31,
    12: 32,
    13: 33,
    14: 34,
    15: 35,
    16: 36,
    17: 37,
    18: 38,
    19: 39,
    20: 41,
    21: 47,
    22: 48,
    23: 55,
    24: 56,
    25: 61,
    26: 62,
    27: 65,
    28: 66,
    29: 69,
    30: 70,
}


def block_layers(descriptor):
    return {b["index"]: [layer["name"] for layer in b["layers"]] for b in descriptor["blocks"]}


def _same_kind(small_name, ht_name):
    # Shifted and plain windows share the weight layout; only the grid differs.
    return small_name == ht_name or small_name.replace("_shifted", "") == ht_name.replace("_shifted", "")


def small_records(ht, ht_desc, small_desc):
    ht_layers = block_layers(ht_desc)
    small_layers = block_layers(small_desc)
    records = []
    for s in sorted(small_layers):
        h = SMALL_FROM_HT[s]
        names = small_layers[s]
        ht_names = ht_layers[h]
        if len(names) != len(ht_names):
            raise ValueError(f"block{s} has {len(names)} layers but ht block{h} has {len(ht_names)}")
        for i, (small_name, ht_name) in enumerate(zip(names, ht_names)):
            if not _same_kind(small_name, ht_name):
                raise ValueError(f"block{s} layer{i} is {small_name!r} but ht block{h} layer{i} is {ht_name!r}")
            records.append((f"block{s}.layer{i}.layer", ht[f"block{h}.layer{i}.layer"]))
    records.append(("block30.layer0.blend_scale", ht["block70.layer0.blend_scale"]))
    return records


def main(ht_path, out):
    out = Path(out)
    ht = dict(dlssnrw1_to_inventory.record_payloads(Path(ht_path).read_bytes()))
    ht_desc = json.loads((MODEL_TOOLS / "descriptor.json").read_text())
    small_desc = json.loads((MODEL_TOOLS / "descriptor-small.json").read_text())
    records = small_records(ht, ht_desc, small_desc)
    small_w1 = out / "small.dlssnrw1"
    write_dlssnrw1(records, small_w1)
    build_model_pack(
        small_w1,
        out / "work",
        MODEL_TOOLS / "descriptor-small.json",
        "block30.layer0.layer",
        MODEL_TOOLS / "model-files-small.txt",
        out / "dlssnr-small.bin",
    )
    print(f"small pack: {out / 'dlssnr-small.bin'} ({len(records)} records)")


if __name__ == "__main__":
    main(*sys.argv[1:3])
