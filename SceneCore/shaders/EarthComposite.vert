#version 450

layout(location = 0) out vec2 uv;

void main()
{
    // Positive Vulkan viewport: NDC (-1,-1) is the upper-left corner.
    uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
