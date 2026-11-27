"""Google UVQ 1.5(PyTorch)를 단일 ONNX 모델로 내보내고 PyTorch 결과와 비교함.

제품 이미지가 아닌 일회용 Python 환경에서 실행함:
  pip install torch==2.8.0 torchvision==0.23.0 --index-url https://download.pytorch.org/whl/cpu
  pip install onnx==1.18.0 onnxruntime==1.22.0 numpy
  python -I uvq_to_onnx.py <uvq repo checkout> <out.onnx> [frames.rgb]

모델 입출력: 입력 "frame" float32 (1,3,1080,1920), [-1,1] 범위 RGB(= rgb24 * 2/255 - 1. 프레임은 UVQ의
utils/video_reader.py와 같이 ffmpeg `fps=N:start_time=0:round=up,scale=w=1920:h=1080:flags=bicubic,format=rgb24`로 만듦).
출력 "score" (1,1), 범위 1..5.
frames.rgb(선택): 실제 콘텐츠로 비교할 raw rgb24 1920x1080 프레임.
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
    ref = [model(t).item() for t in inputs]  # 패치 전 PyTorch 기준값

# 내보내기 전용 패치(수치 결과 동일):
# 1. x.to_dense()는 dense 텐서에서 아무 일도 안 하지만 ONNX로 내보낼 수 없음.
custom_nn_layers.PermuteLayerNHWC.forward = lambda self, x: x.permute(*self.dims)


# 2. tracer가 AdaptiveAvgPool2d 앞에서 정적 shape을 잃음. 입력 크기가 고정(1080x1920)이므로
#    trace 시점의 실제 shape에서 구한 커널로 avg_pool2d를 사용함(정확히 나눠떨어지는지 assert함).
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
