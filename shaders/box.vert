#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;
layout(location = 2) in vec3 in_normal;

layout(std140, set = 0, binding = 0) uniform Scene {
    mat4 model;
    mat4 view_projection;
    mat4 normal_matrix;
    vec4 camera_position;
    vec4 light_direction;
    vec4 light_color_intensity;
    vec4 ambient_color_intensity;
    vec4 albedo;
    vec4 specular_shininess;
} scene;

layout(location = 0) out vec3 vertex_color;
layout(location = 1) out vec3 world_position;
layout(location = 2) out vec3 world_normal;

void main() {
    vec4 position = scene.model * vec4(in_position, 1.0);
    gl_Position = scene.view_projection * position;
    vertex_color = in_color;
    world_position = position.xyz;
    world_normal = mat3(scene.normal_matrix) * in_normal;
}
