#version 450
// Superficie RGBA premultiplicada que dibuja la CPU. El blend del pipeline es ONE / ONE_MINUS_SRC_ALPHA.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_overlay;

void main() {
    o_color = texture(u_overlay, v_uv);
}
