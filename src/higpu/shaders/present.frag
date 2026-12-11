#version 450
// The picture (0x00RRGGBB words, as the core makes it) shown a pixel to a pixel.
layout(location = 0) in vec2 place;
layout(location = 0) out vec4 colour;
layout(set = 0, binding = 0) uniform usampler2D picture;
layout(push_constant) uniform Constants {
	ivec2 size;
} c;

void main() {
	ivec2 p = min(ivec2(place * vec2(c.size)), c.size - 1);
	uint w = texelFetch(picture, p, 0).r;
	colour = vec4(float(w >> 16 & 0xffu), float(w >> 8 & 0xffu), float(w & 0xffu), 255.0) / 255.0;
}
