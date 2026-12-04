#version 450

layout(location = 0) in vec3 in_position;

layout(std140, set = 0, binding = 0) uniform Scene {
    mat4 model;
    mat4 view_projection;
    mat4 normal_matrix;
    mat4 light_view_projection;
    vec4 camera_position;
    vec4 light_direction;
    vec4 light_color_intensity;
    vec4 ambient_color_intensity;
    vec4 albedo;
    vec4 specular_shininess;
    vec4 shadow_parameters;
} scene;

void main() {
    gl_Position = scene.light_view_projection * scene.model * vec4(in_position, 1.0);
}
