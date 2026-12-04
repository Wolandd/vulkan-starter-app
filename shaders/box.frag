#version 450

layout(location = 0) in vec2 texture_uv;
layout(location = 1) in vec3 world_position;
layout(location = 2) in vec3 world_normal;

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

layout(set = 0, binding = 1) uniform sampler2D albedo_texture;
layout(set = 0, binding = 2) uniform sampler2DShadow shadow_map;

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

    vec3 base_color = scene.albedo.rgb;
    if (scene.albedo.w > 0.5) {
        base_color *= texture(albedo_texture, texture_uv).rgb;
    }
    vec3 ambient = scene.ambient_color_intensity.rgb * scene.ambient_color_intensity.w * base_color;
    vec3 direct = scene.light_color_intensity.rgb * scene.light_color_intensity.w *
                  (diffuse * base_color + specular * scene.specular_shininess.rgb);
    vec4 light_clip = scene.light_view_projection * vec4(world_position, 1.0);
    vec3 light_ndc = light_clip.xyz / light_clip.w;
    vec2 shadow_uv = light_ndc.xy * 0.5 + 0.5;
    float visibility = 1.0;
    if (all(greaterThanEqual(shadow_uv, vec2(0.0))) &&
        all(lessThanEqual(shadow_uv, vec2(1.0))) &&
        light_ndc.z >= 0.0 && light_ndc.z <= 1.0) {
        // Z уже в диапазоне Vulkan 0..1, пересчитываем только XY.
        visibility = texture(shadow_map, vec3(shadow_uv, light_ndc.z - scene.shadow_parameters.x));
    }
    out_color = vec4(clamp(ambient + visibility * direct, 0.0, 1.0), 1.0);
}
