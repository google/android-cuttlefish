#version 460

precision highp float;
precision highp int;

layout(set = 0, binding = 0) uniform mediump sampler2D uTexture;

layout(location = 0) noperspective in vec2 iUV;

layout(location = 0) out vec4 oColor;

void main() {
    oColor = texture(uTexture, iUV);
}
