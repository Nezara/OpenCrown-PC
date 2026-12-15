#version 450
// FSR passes (easu.frag, rcas.frag): present.vert's triangle without the uv output. The FSR shaders work from
// gl_FragCoord, and D3D12 rejects a pipeline whose pixel shader skips an output the vertex shader writes first.
void main() {
  vec2 t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);  // (0,0) (2,0) (0,2)
  gl_Position = vec4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
}
