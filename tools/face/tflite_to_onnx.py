#!/usr/bin/env python3
"""MediaPipe face models (TFLite, Apache-2.0) -> ONNX for MyOBS «Лицо».

Reproduces data/face/models/*.onnx from the official MediaPipe Python wheel:
  pip download --no-deps --only-binary=:all: --platform manylinux_2_17_x86_64 --python-version 3.12 mediapipe==0.10.18
  unzip -j mediapipe-0.10.18-*.whl mediapipe/modules/face_landmark/face_landmark.tflite \
        mediapipe/modules/face_detection/face_detection_short_range.tflite
  python tflite_to_onnx.py face_landmark.tflite face_landmark.onnx
  python tflite_to_onnx.py face_detection_short_range.tflite face_detection_short_range.onnx
Needs: pip install tflite onnx numpy (and ai-edge-litert + onnxruntime for --check).

Only the operators these two networks use. The graph runs in NCHW (ONNX's layout); the input stays NHWC
as in MediaPipe ([1, H, W, 3], RGB, 0..1 for the landmarks, -1..1 for the detector) and the outputs keep
their TFLite shapes and names, so the numbers are the same as MediaPipe's.
"""
import sys

import numpy as np
import onnx
import tflite
from onnx import TensorProto, helper, numpy_helper

OPS = {v: k for k, v in tflite.BuiltinOperator.__dict__.items() if not k.startswith('_')}
ACT = {0: None, 1: 'Relu', 3: 'Relu6'}
TO_NCHW = {0: 0, 1: 2, 2: 3, 3: 1}


def convert(src, dst):
    buf = open(src, 'rb').read()
    model = tflite.Model.GetRootAsModel(buf, 0)
    g = model.Subgraphs(0)
    nodes, inits = [], []
    consts = {}      # tensor index -> numpy (float32)
    nchw = set()     # tensors held in NCHW
    names = {}

    def tname(i):
        if i not in names:
            names[i] = g.Tensors(i).Name().decode()
        return names[i]

    def shape(i):
        return [int(v) for v in g.Tensors(i).ShapeAsNumpy()]

    def const(i):
        if i in consts:
            return consts[i]
        t = g.Tensors(i)
        data = model.Buffers(t.Buffer()).DataAsNumpy()
        if isinstance(data, int) or data is None or len(data) == 0:
            return None
        dt = {0: np.float32, 1: np.float16, 2: np.int32, 4: np.int64, 3: np.uint8, 9: np.int8}[t.Type()]
        arr = np.frombuffer(data.tobytes(), dtype=dt).reshape(shape(i))
        return arr

    uid = [0]

    def fresh(base):
        uid[0] += 1
        return f'{base}__{uid[0]}'

    def add_init(arr, base):
        n = fresh(base)
        inits.append(numpy_helper.from_array(np.ascontiguousarray(arr), n))
        return n

    def same_pads(in_hw, k, s):
        pads_b, pads_e = [], []
        for d in range(2):
            out = -(-in_hw[d] // s[d])
            total = max((out - 1) * s[d] + k[d] - in_hw[d], 0)
            pads_b.append(total // 2)
            pads_e.append(total - total // 2)
        return pads_b + pads_e

    def act(out_name, fused):
        a = ACT.get(fused)
        if fused not in ACT:
            raise RuntimeError(f'activation {fused}')
        if a is None:
            return out_name, None
        tmp = fresh(out_name + '_pre')
        return tmp, (a, tmp, out_name)

    gin = g.Inputs(0)
    in_shape = shape(gin)
    onnx_in = helper.make_tensor_value_info(tname(gin), TensorProto.FLOAT, in_shape)
    nodes.append(helper.make_node('Transpose', [tname(gin)], [tname(gin) + '_nchw'], perm=[0, 3, 1, 2]))
    names[gin] = tname(gin) + '_nchw'
    nchw.add(gin)

    for oi in range(g.OperatorsLength()):
        op = g.Operators(oi)
        code = model.OperatorCodes(op.OpcodeIndex())
        bc = max(code.BuiltinCode(), code.DeprecatedBuiltinCode())
        kind = OPS[bc]
        ins = [op.Inputs(j) for j in range(op.InputsLength())]
        outs = [op.Outputs(j) for j in range(op.OutputsLength())]
        o = outs[0]
        opt = op.BuiltinOptions()
        if kind == 'DEQUANTIZE':
            consts[o] = const(ins[0]).astype(np.float32)
            continue
        if kind in ('CONV_2D', 'DEPTHWISE_CONV_2D'):
            w = consts.get(ins[1]) if ins[1] in consts else const(ins[1]).astype(np.float32)
            b = consts.get(ins[2]) if ins[2] in consts else const(ins[2]).astype(np.float32)
            if kind == 'CONV_2D':
                o2 = tflite.Conv2DOptions()
                o2.Init(opt.Bytes, opt.Pos)
                W = w.transpose(0, 3, 1, 2)  # OHWI -> OIHW
                group = 1
            else:
                o2 = tflite.DepthwiseConv2DOptions()
                o2.Init(opt.Bytes, opt.Pos)
                C = w.shape[3]
                W = w.transpose(3, 0, 1, 2)  # 1HWC -> C1HW
                group = shape(ins[0])[3]
                if C != group:
                    raise RuntimeError('depth multiplier')
            s = [o2.StrideH(), o2.StrideW()]
            if o2.DilationHFactor() != 1 or o2.DilationWFactor() != 1:
                raise RuntimeError('dilation')
            ish = shape(ins[0])
            k = [W.shape[2], W.shape[3]]
            pads = same_pads(ish[1:3], k, s) if o2.Padding() == 0 else [0, 0, 0, 0]
            out_name, post = act(tname(o), o2.FusedActivationFunction())
            nodes.append(helper.make_node('Conv', [tname(ins[0]), add_init(W, 'w'), add_init(b, 'b')], [out_name],
                                          strides=s, pads=pads, group=group, kernel_shape=k))
            if post:
                nodes.append(helper.make_node(post[0], [post[1]], [post[2]]))
            nchw.add(o)
        elif kind == 'MAX_POOL_2D':
            o2 = tflite.Pool2DOptions()
            o2.Init(opt.Bytes, opt.Pos)
            k = [o2.FilterHeight(), o2.FilterWidth()]
            s = [o2.StrideH(), o2.StrideW()]
            pads = same_pads(shape(ins[0])[1:3], k, s) if o2.Padding() == 0 else [0, 0, 0, 0]
            nodes.append(helper.make_node('MaxPool', [tname(ins[0])], [tname(o)], kernel_shape=k, strides=s, pads=pads))
            nchw.add(o)
        elif kind == 'ADD':
            o2 = tflite.AddOptions()
            o2.Init(opt.Bytes, opt.Pos)
            out_name, post = act(tname(o), o2.FusedActivationFunction())
            nodes.append(helper.make_node('Add', [tname(ins[0]), tname(ins[1])], [out_name]))
            if post:
                nodes.append(helper.make_node(post[0], [post[1]], [post[2]]))
            if ins[0] in nchw:
                nchw.add(o)
        elif kind == 'RELU':
            nodes.append(helper.make_node('Relu', [tname(ins[0])], [tname(o)]))
            if ins[0] in nchw:
                nchw.add(o)
        elif kind == 'PRELU':
            a = consts.get(ins[1]) if ins[1] in consts else const(ins[1]).astype(np.float32)
            C = shape(ins[0])[3]
            a = np.broadcast_to(a.reshape(-1), (C,)).reshape(C, 1, 1).astype(np.float32)
            nodes.append(helper.make_node('PRelu', [tname(ins[0]), add_init(a, 'alpha')], [tname(o)]))
            nchw.add(o)
        elif kind == 'PAD':
            p = const(ins[1]).astype(np.int64)  # [4,2] NHWC
            order = [0, 3, 1, 2]
            pads = [p[d][0] for d in order] + [p[d][1] for d in order]
            nodes.append(helper.make_node('Pad', [tname(ins[0]), add_init(np.array(pads, np.int64), 'pads')], [tname(o)]))
            nchw.add(o)
        elif kind == 'RESHAPE':
            src_name = tname(ins[0])
            if ins[0] in nchw:
                t = fresh(src_name + '_nhwc')
                nodes.append(helper.make_node('Transpose', [src_name], [t], perm=[0, 2, 3, 1]))
                src_name = t
            nodes.append(helper.make_node('Reshape', [src_name, add_init(np.array(shape(o), np.int64), 'shape')], [tname(o)]))
        elif kind == 'CONCATENATION':
            o2 = tflite.ConcatenationOptions()
            o2.Init(opt.Bytes, opt.Pos)
            axis = o2.Axis()
            r = len(shape(o))
            if axis < 0:
                axis += r
            if all(i in nchw for i in ins) and r == 4:
                axis = TO_NCHW[axis]
                nchw.add(o)
            elif any(i in nchw for i in ins):
                raise RuntimeError('mixed layout concat')
            nodes.append(helper.make_node('Concat', [tname(i) for i in ins], [tname(o)], axis=axis))
        else:
            raise RuntimeError(f'operator {kind} not handled')

    outputs = []
    for j in range(g.OutputsLength()):
        oi = g.Outputs(j)
        final = g.Tensors(oi).Name().decode()
        if oi in nchw:
            internal = fresh(final + '_nchw')
            for n in nodes:
                for q in range(len(n.output)):
                    if n.output[q] == final:
                        n.output[q] = internal
                for q in range(len(n.input)):
                    if n.input[q] == final:
                        n.input[q] = internal
            nodes.append(helper.make_node('Transpose', [internal], [final], perm=[0, 2, 3, 1]))
        outputs.append(helper.make_tensor_value_info(final, TensorProto.FLOAT, shape(oi)))

    graph = helper.make_graph(nodes, 'mediapipe', [onnx_in], outputs, inits)
    m = helper.make_model(graph, opset_imports=[helper.make_opsetid('', 17)], producer_name='myobs tflite_to_onnx')
    m.ir_version = 8
    onnx.checker.check_model(m)
    onnx.save(m, dst)


def check(src, dst):
    import onnxruntime as ort
    from ai_edge_litert.interpreter import Interpreter
    it = Interpreter(model_path=src)
    it.allocate_tensors()
    d = it.get_input_details()[0]
    rng = np.random.default_rng(1)
    x = rng.random(d['shape'], dtype=np.float32)
    it.set_tensor(d['index'], x)
    it.invoke()
    s = ort.InferenceSession(dst, providers=['CPUExecutionProvider'])
    got = s.run(None, {s.get_inputs()[0].name: x})
    for od, gv in zip(it.get_output_details(), got):
        ref = it.get_tensor(od['index'])
        print(od['name'], ref.shape, gv.shape, 'max abs diff', float(np.abs(ref - gv).max()), 'ref range', float(np.abs(ref).max()))


if __name__ == '__main__':
    convert(sys.argv[1], sys.argv[2])
    if '--check' in sys.argv:
        check(sys.argv[1], sys.argv[2])
