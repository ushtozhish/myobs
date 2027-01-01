# MyOBS «Метки ИИ» (click-to-select objects in the AI key): Segment Anything 2.1 (Meta, Apache-2.0) to ONNX.
#
# Two graphs, the way the key uses them:
#   sam2_encoder.onnx  image [1,3,1024,1024] float RGB 0..255 (the frame squashed to 1024 x 1024, as SAM 2 does)
#                      -> image_embed [1,256,64,64], high_res_feats_0 [1,32,256,256], high_res_feats_1 [1,64,128,128]
#                      (ImageNet normalisation and SAM 2's «no memory» embedding inside)
#   sam2_decoder.onnx  image_embed, high_res_feats_0, high_res_feats_1,
#                      point_coords [1,N,2] float (pixels of the 1024 x 1024 picture), point_labels [1,N] float
#                      (1 = this object, 0 = not this object)
#                      -> masks [1,4,256,256] logits (0: the one-mask answer, 1..3: the three guesses for one
#                      click), iou_predictions [1,4]
# Run by ci/build-app.ps1 (CPU torch): python sam2_export.py <checkpoint.pt> <config name> <out dir>
# Without a checkpoint ("-") the weights are random: a check of the export itself (tests of the script).
import sys

import torch
from sam2.build_sam import build_sam2


class Encoder(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m
        self.register_buffer("mean", torch.tensor([0.485, 0.456, 0.406]).view(1, 3, 1, 1) * 255.0)
        self.register_buffer("std", torch.tensor([0.229, 0.224, 0.225]).view(1, 3, 1, 1) * 255.0)

    def forward(self, image):
        x = (image - self.mean) / self.std
        out = self.m.forward_image(x)
        _, feats, _, sizes = self.m._prepare_backbone_features(out)
        if self.m.directly_add_no_mem_embed:
            feats[-1] = feats[-1] + self.m.no_mem_embed
        maps = [f.permute(1, 2, 0).reshape(1, -1, s[0], s[1]) for f, s in zip(feats, sizes)]
        return maps[2], maps[0], maps[1]


class Decoder(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m

    def forward(self, image_embed, high_res_feats_0, high_res_feats_1, point_coords, point_labels):
        pe = self.m.sam_prompt_encoder
        sparse = pe._embed_points(point_coords, point_labels, pad=True)
        dense = pe.no_mask_embed.weight.reshape(1, -1, 1, 1).expand(1, -1, image_embed.shape[2], image_embed.shape[3])
        masks, iou, _, _ = self.m.sam_mask_decoder.predict_masks(
            image_embeddings=image_embed,
            image_pe=pe.get_dense_pe(),
            sparse_prompt_embeddings=sparse,
            dense_prompt_embeddings=dense,
            repeat_image=False,
            high_res_features=[high_res_feats_0, high_res_feats_1],
        )
        return masks, iou


def main():
    ckpt, cfg, out = sys.argv[1], sys.argv[2], sys.argv[3]
    model = build_sam2(cfg, None if ckpt == "-" else ckpt, device="cpu")
    model.eval()
    enc, dec = Encoder(model).eval(), Decoder(model).eval()
    img = torch.rand(1, 3, 1024, 1024) * 255.0
    with torch.no_grad():
        e, h0, h1 = enc(img)
        torch.onnx.export(enc, (img,), f"{out}/sam2_encoder.onnx", input_names=["image"],
                          output_names=["image_embed", "high_res_feats_0", "high_res_feats_1"],
                          opset_version=17, dynamo=False)
        pts = torch.tensor([[[500.0, 400.0], [200.0, 300.0]]])
        lab = torch.tensor([[1.0, 0.0]])
        torch.onnx.export(dec, (e, h0, h1, pts, lab), f"{out}/sam2_decoder.onnx",
                          input_names=["image_embed", "high_res_feats_0", "high_res_feats_1", "point_coords", "point_labels"],
                          output_names=["masks", "iou_predictions"],
                          dynamic_axes={"point_coords": {1: "n"}, "point_labels": {1: "n"}},
                          opset_version=17, dynamo=False)
        # the ONNX graphs give what torch gives (one point and three points)
        import numpy as np
        import onnxruntime as ort
        se = ort.InferenceSession(f"{out}/sam2_encoder.onnx", providers=["CPUExecutionProvider"])
        sd = ort.InferenceSession(f"{out}/sam2_decoder.onnx", providers=["CPUExecutionProvider"])
        oe = se.run(None, {"image": img.numpy()})
        print("encoder max diff", max(float(np.abs(a - b.numpy()).max()) for a, b in zip(oe, (e, h0, h1))))
        for n in (1, 3):
            p = torch.rand(1, n, 2) * 1024.0
            l = torch.ones(1, n)
            tm, ti = dec(e, h0, h1, p, l)
            om, oi = sd.run(None, {"image_embed": oe[0], "high_res_feats_0": oe[1], "high_res_feats_1": oe[2],
                                   "point_coords": p.numpy(), "point_labels": l.numpy()})
            print(f"decoder {n} point(s): masks {om.shape} max diff {float(np.abs(om - tm.numpy()).max()):.4f}, iou {oi}")


if __name__ == "__main__":
    main()
