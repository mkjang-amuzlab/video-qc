"""Export Google UVQ 1.5 (PyTorch) to a single ONNX model and check it against PyTorch.

Run in a throwaway Python env (not the product image):
  pip install torch==2.8.0 torchvision==0.23.0 --index-url https://download.pytorch.org/whl/cpu
  pip install onnx==1.18.0 onnxruntime==1.22.0 numpy
  python -I uvq_to_onnx.py <uvq repo checkout> <out.onnx> [frames.rgb]

Model I/O: input "frame" float32 (1,3,1080,1920), RGB in [-1,1] (= rgb24 * 2/255 - 1, frame
made with ffmpeg `fps=N:start_time=0:round=up,scale=w=1920:h=1080:flags=bicubic,format=rgb24`
as in UVQ's utils/video_reader.py); output "score" (1,1), range 1..5.
frames.rgb (optional): raw rgb24 1920x1080 frames to compare on real content.
"""
import sys

import numpy as np
import onnxruntime as ort
import torch

uvq_dir, out_path = sys.argv[1], sys.argv[2]
sys.path.insert(0, uvq_dir)
from uvq1p5_pytorch.utils import custom_nn_layers, uvq1p5  # noqa: E402


class Frame(torch.nn.Module):
    def __init__(self, core):
        super().__init__()
        self.core = core

    def forward(self, frame):  # (1,3,H,W) -> (1,1)
        return self.core(frame.unsqueeze(1))


model = Frame(uvq1p5.UVQ1p5().uvq1p5_core).eval()
torch.manual_seed(0)
inputs = [torch.rand(1, 3, 1080, 1920) * 2 - 1]
if len(sys.argv) > 3:
    raw = np.fromfile(sys.argv[3], np.uint8).reshape(-1, 1080, 1920, 3)
    inputs += [torch.from_numpy(f.astype(np.float32) * (2 / 255) - 1).permute(2, 0, 1)[None] for f in raw]
with torch.inference_mode():
    ref = [model(t).item() for t in inputs]  # unpatched PyTorch reference

# Export-only patches (numerically identical):
# 1. x.to_dense() is a no-op on dense tensors but has no ONNX export.
custom_nn_layers.PermuteLayerNHWC.forward = lambda self, x: x.permute(*self.dims)


# 2. The tracer loses static shapes before AdaptiveAvgPool2d. Input size is fixed (1080x1920), so
#    use avg_pool2d with the kernel taken from the concrete shape at trace time (asserted exact).
def fixed_pool(self, x):
    o = self.output_size
    (h, w), (oh, ow) = x.shape[-2:], (o, o) if isinstance(o, int) else o
    assert h % oh == 0 and w % ow == 0, (h, w, oh, ow)
    return torch.nn.functional.avg_pool2d(x, (int(h) // oh, int(w) // ow))


torch.nn.AdaptiveAvgPool2d.forward = fixed_pool

torch.onnx.export(model, (inputs[0],), out_path, input_names=["frame"], output_names=["score"],
                  opset_version=17, dynamo=False)

sess = ort.InferenceSession(out_path, providers=["CPUExecutionProvider"])
worst = 0.0
for t, a in zip(inputs, ref):
    b = sess.run(None, {"frame": t.numpy()})[0].item()
    worst = max(worst, abs(a - b))
    print(f"torch {a:.5f}  onnx {b:.5f}")
print(f"max abs diff {worst:.2e} over {len(inputs)} inputs")
assert worst < 1e-3
