#version 450

layout(location = 0) in vec2 texture_uv;
layout(location = 1) in vec3 world_position;
layout(location = 2) in vec3 world_normal;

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

layout(set = 0, binding = 1) uniform sampler2D albedo_texture;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 N = normalize(world_normal);
    vec3 L = -scene.light_direction.xyz;
    vec3 to_camera = scene.camera_position.xyz - world_position;
    vec3 V = to_camera / max(length(to_camera), 0.0001);
    vec3 halfway = L + V;
    vec3 H = halfway / max(length(halfway), 0.0001);

    float diffuse = max(dot(N, L), 0.0);
    float specular = 0.0;
    if (diffuse > 0.0) {
        specular = pow(max(dot(N, H), 0.0), scene.specular_shininess.w);
    }

    vec3 base_color = texture(albedo_texture, texture_uv).rgb * scene.albedo.rgb;
    vec3 ambient = scene.ambient_color_intensity.rgb * scene.ambient_color_intensity.w * base_color;
    vec3 direct = scene.light_color_intensity.rgb * scene.light_color_intensity.w *
                  (diffuse * base_color + specular * scene.specular_shininess.rgb);
    out_color = vec4(clamp(ambient + direct, 0.0, 1.0), 1.0);
}
