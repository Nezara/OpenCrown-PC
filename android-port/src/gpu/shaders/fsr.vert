#version 450
// Full-viewport triangle for fsr_rcas.frag (which works from gl_FragCoord; the viewport is the letterbox rect).
void main() {
  vec2 t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);  // (0,0) (2,0) (0,2)
  gl_Position = vec4(t.x * 2.0 - 1.0, t.y * 2.0 - 1.0, 0.0, 1.0);
}
