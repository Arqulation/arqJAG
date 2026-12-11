#version 450
// A triangle over the whole target, with where each corner is in the picture (0 to 1).
layout(location = 0) out vec2 place;

void main() {
	vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
	place = p;
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
