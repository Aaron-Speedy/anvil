#version 450
layout(location = 0) in vec3 normal;
layout(location = 1) flat in int id;
layout(location = 0) out vec4 color;
void main()
{
    float l = normal.x * 0.4 + normal.y * 0.7 + normal.z * 0.6, lit = 0.15 + 0.85 * max(l, 0.0);
    int h = int(uint(id) * 2654435761u >> 16);
    color = vec4(lit * float(h & 255) / 255.0, lit * float(h >> 8 & 255) / 255.0,
                 lit * (0.5 + 0.5 * float(id % 7) / 6.0), 1.0);
}
