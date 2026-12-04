#include "application.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

#include <glm/glm.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <imgui.h>

namespace application {
namespace {

struct Vertex {
	glm::vec3 position;
	glm::vec3 color;
	glm::vec3 normal{};
};

// В std140 проще держать параметры блоками по 16 байт.
struct alignas(16) SceneUniform {
	glm::mat4 model;
	glm::mat4 view_projection;
	glm::mat4 normal_matrix;
	glm::vec4 camera_position;
	glm::vec4 light_direction;
	glm::vec4 light_color_intensity;
	glm::vec4 ambient_color_intensity;
	glm::vec4 albedo;
	glm::vec4 specular_shininess;
};

static_assert(sizeof(glm::mat4) == 64 && sizeof(glm::vec4) == 16);
static_assert(offsetof(SceneUniform, camera_position) == 192);
static_assert(offsetof(SceneUniform, specular_shininess) == 272);
static_assert(sizeof(SceneUniform) == 288);

// Размеры: 2 x 1.5 x 1.
const std::array<glm::vec3, 8> corners = {{
	{ -1.0f, -0.75f, -0.5f },
	{  1.0f, -0.75f, -0.5f },
	{  1.0f,  0.75f, -0.5f },
	{ -1.0f,  0.75f, -0.5f },
	{ -1.0f, -0.75f,  0.5f },
	{  1.0f, -0.75f,  0.5f },
	{  1.0f,  0.75f,  0.5f },
	{ -1.0f,  0.75f,  0.5f },
}};

const std::array<glm::vec3, 6> face_colors = {{
	{ 0.65f, 0.30f, 0.85f },
	{ 1.00f, 0.45f, 0.15f },
	{ 0.15f, 0.80f, 0.85f },
	{ 0.15f, 0.40f, 0.95f },
	{ 0.90f, 0.20f, 0.30f },
	{ 0.30f, 0.85f, 0.40f },
}};

// Дубли углов нужны для разных цветов граней.
std::array<Vertex, 24> vertices = {{
	{ corners[0], face_colors[0] }, { corners[3], face_colors[0] },
	{ corners[2], face_colors[0] }, { corners[1], face_colors[0] },
	{ corners[4], face_colors[1] }, { corners[5], face_colors[1] },
	{ corners[6], face_colors[1] }, { corners[7], face_colors[1] },
	{ corners[0], face_colors[2] }, { corners[4], face_colors[2] },
	{ corners[7], face_colors[2] }, { corners[3], face_colors[2] },
	{ corners[1], face_colors[3] }, { corners[2], face_colors[3] },
	{ corners[6], face_colors[3] }, { corners[5], face_colors[3] },
	{ corners[0], face_colors[4] }, { corners[1], face_colors[4] },
	{ corners[5], face_colors[4] }, { corners[4], face_colors[4] },
	{ corners[3], face_colors[5] }, { corners[7], face_colors[5] },
	{ corners[6], face_colors[5] }, { corners[2], face_colors[5] },
}};

constexpr std::array<uint16_t, 36> indices = {
	 0,  1,  2,   0,  2,  3, // -Z
	 4,  5,  6,   4,  6,  7, // +Z
	 8,  9, 10,   8, 10, 11, // -X
	12, 13, 14,  12, 14, 15, // +X
	16, 17, 18,  16, 18, 19, // -Y
	20, 21, 22,  20, 22, 23, // +Y
};

VkBuffer vertex_buffer = VK_NULL_HANDLE;
VkBuffer index_buffer = VK_NULL_HANDLE;
VmaAllocation vertex_allocation = nullptr;
VmaAllocation index_allocation = nullptr;
VkBuffer uniform_buffer = VK_NULL_HANDLE;
VmaAllocation uniform_allocation = nullptr;
void* uniform_mapped = nullptr;
VkDescriptorSetLayout descriptor_layout = VK_NULL_HANDLE;
VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
VkPipeline pipeline = VK_NULL_HANDLE;

glm::vec3 position(0.0f);
glm::vec3 rotation_degrees(0.0f);
glm::vec3 scale(1.0f);
int projection_type = 0;

const glm::vec3 default_camera_position(4, 3, 5);
const glm::vec3 default_camera_direction = glm::normalize(-default_camera_position);
const float default_yaw = glm::degrees(std::atan2(default_camera_direction.z,
												 default_camera_direction.x));
const float default_pitch = glm::degrees(std::asin(default_camera_direction.y));
glm::vec3 camera_position = default_camera_position;
float camera_yaw = default_yaw;
float camera_pitch = default_pitch;
float camera_fov = 45.0f;
float ortho_half_height = 2.5f;

glm::vec3 light_direction(-0.5f, -1.0f, -0.8f);
glm::vec3 light_color(1.0f);
float light_intensity = 1.0f;
glm::vec3 ambient_color(1.0f);
float ambient_intensity = 0.15f;
glm::vec3 albedo(1.0f);
glm::vec3 specular_color(0.5f);
float shininess = 32.0f;

void generateNormals() {
	for (size_t face = 0; face < vertices.size(); face += 4) {
		const glm::vec3 edge1 = vertices[face + 1].position - vertices[face].position;
		const glm::vec3 edge2 = vertices[face + 2].position - vertices[face].position;
		const glm::vec3 normal = glm::normalize(glm::cross(edge1, edge2));
		for (size_t corner = 0; corner < 4; ++corner) {
			vertices[face + corner].normal = normal;
		}
	}
}

bool checkResult(VkResult result, const char* operation) {
	if (result == VK_SUCCESS) {
		return true;
	}
	std::cerr << operation << " failed (VkResult " << result << ")\n";
	return false;
}

bool createBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage,
				  VkBuffer& buffer, VmaAllocation& allocation, void** mapped_data = nullptr) {
	const auto& context = graphics::internal::context;
	const VkBufferCreateInfo buffer_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = size,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	// Буфер маленький, заполняем с CPU.
	const VmaAllocationCreateInfo allocation_info = {
		.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
				 VMA_ALLOCATION_CREATE_MAPPED_BIT,
		.usage = VMA_MEMORY_USAGE_AUTO,
	};
	VmaAllocationInfo mapped{};
	if (!checkResult(vmaCreateBuffer(context.allocator, &buffer_info, &allocation_info,
									 &buffer, &allocation, &mapped), "vmaCreateBuffer")) {
		return false;
	}
	if (mapped_data != nullptr) {
		*mapped_data = mapped.pMappedData;
	}
	if (data != nullptr) {
		std::memcpy(mapped.pMappedData, data, static_cast<size_t>(size));
		// Без flush GPU может не увидеть запись.
		return checkResult(vmaFlushAllocation(context.allocator, allocation, 0, size),
						   "vmaFlushAllocation");
	}
	return true;
}

bool createUniformResources() {
	const auto& context = graphics::internal::context;
	if (!createBuffer(nullptr, sizeof(SceneUniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
					  uniform_buffer, uniform_allocation, &uniform_mapped)) {
		return false;
	}
	const VkDescriptorSetLayoutBinding binding = {
		.binding = 0,
		.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		.descriptorCount = 1,
		.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
	};
	const VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 1,
		.pBindings = &binding,
	};
	if (!checkResult(vkCreateDescriptorSetLayout(context.device, &layout_info, nullptr,
												   &descriptor_layout), "vkCreateDescriptorSetLayout")) {
		return false;
	}
	const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 };
	const VkDescriptorPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets = 1,
		.poolSizeCount = 1,
		.pPoolSizes = &pool_size,
	};
	if (!checkResult(vkCreateDescriptorPool(context.device, &pool_info, nullptr,
											  &descriptor_pool), "vkCreateDescriptorPool")) {
		return false;
	}
	const VkDescriptorSetAllocateInfo allocate_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = descriptor_pool,
		.descriptorSetCount = 1,
		.pSetLayouts = &descriptor_layout,
	};
	if (!checkResult(vkAllocateDescriptorSets(context.device, &allocate_info, &descriptor_set),
					 "vkAllocateDescriptorSets")) {
		return false;
	}
	const VkDescriptorBufferInfo buffer_info = {
		.buffer = uniform_buffer,
		.offset = 0,
		.range = sizeof(SceneUniform),
	};
	const VkWriteDescriptorSet write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = descriptor_set,
		.dstBinding = 0,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		.pBufferInfo = &buffer_info,
	};
	vkUpdateDescriptorSets(context.device, 1, &write, 0, nullptr);
	return true;
}

bool loadShader(const char* path, VkShaderModule& module) {
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	if (!file) {
		std::cerr << "Cannot open shader: " << path << '\n';
		return false;
	}
	const std::streamsize byte_count = file.tellg();
	if (byte_count <= 0 || byte_count % sizeof(uint32_t) != 0) {
		std::cerr << "Invalid SPIR-V size: " << path << '\n';
		return false;
	}
	std::vector<uint32_t> code(static_cast<size_t>(byte_count) / sizeof(uint32_t));
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(code.data()), byte_count)) {
		std::cerr << "Cannot read shader: " << path << '\n';
		return false;
	}
	const VkShaderModuleCreateInfo shader_info = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = static_cast<size_t>(byte_count),
		.pCode = code.data(),
	};
	return checkResult(vkCreateShaderModule(graphics::internal::context.device,
											 &shader_info, nullptr, &module), "vkCreateShaderModule");
}

bool createPipeline() {
	const auto& context = graphics::internal::context;
	VkShaderModule vertex_shader = VK_NULL_HANDLE;
	VkShaderModule fragment_shader = VK_NULL_HANDLE;
	if (!loadShader("shaders/box.vert.spv", vertex_shader)) {
		return false;
	}
	if (!loadShader("shaders/box.frag.spv", fragment_shader)) {
		vkDestroyShaderModule(context.device, vertex_shader, nullptr);
		return false;
	}
	const VkPipelineShaderStageCreateInfo stages[] = {
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex_shader, .pName = "main" },
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment_shader, .pName = "main" },
	};
	const VkVertexInputBindingDescription binding = {
		.binding = 0,
		.stride = sizeof(Vertex),
		.inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
	};
	const VkVertexInputAttributeDescription attributes[] = {
		{ .location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,
		  .offset = offsetof(Vertex, position) },
		{ .location = 1, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,
		  .offset = offsetof(Vertex, color) },
		{ .location = 2, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,
		  .offset = offsetof(Vertex, normal) },
	};
	const VkPipelineVertexInputStateCreateInfo vertex_input = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.vertexBindingDescriptionCount = 1,
		.pVertexBindingDescriptions = &binding,
		.vertexAttributeDescriptionCount = 3,
		.pVertexAttributeDescriptions = attributes,
	};
	const VkPipelineInputAssemblyStateCreateInfo assembly = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	};
	const VkPipelineViewportStateCreateInfo viewport = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1,
		.scissorCount = 1,
	};
	const VkPipelineRasterizationStateCreateInfo rasterization = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL,
		.cullMode = VK_CULL_MODE_BACK_BIT,
		// Учитываем переворот Y.
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
		.lineWidth = 1.0f,
	};
	const VkPipelineMultisampleStateCreateInfo multisampling = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
	};
	const VkPipelineDepthStencilStateCreateInfo depth = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
		.depthTestEnable = VK_TRUE,
		.depthWriteEnable = VK_TRUE,
		.depthCompareOp = VK_COMPARE_OP_LESS,
	};
	const VkPipelineColorBlendAttachmentState color_attachment = {
		.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
						  VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
	};
	const VkPipelineColorBlendStateCreateInfo blending = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments = &color_attachment,
	};
	const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	const VkPipelineDynamicStateCreateInfo dynamic = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.dynamicStateCount = 2,
		.pDynamicStates = dynamic_states,
	};
	const VkGraphicsPipelineCreateInfo pipeline_info = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.stageCount = 2,
		.pStages = stages,
		.pVertexInputState = &vertex_input,
		.pInputAssemblyState = &assembly,
		.pViewportState = &viewport,
		.pRasterizationState = &rasterization,
		.pMultisampleState = &multisampling,
		.pDepthStencilState = &depth,
		.pColorBlendState = &blending,
		.pDynamicState = &dynamic,
		.layout = pipeline_layout,
		.renderPass = context.render_pass,
		.subpass = 0,
	};
	const VkResult result = vkCreateGraphicsPipelines(context.device, VK_NULL_HANDLE, 1,
													 &pipeline_info, nullptr, &pipeline);
	// Модули уже можно освободить.
	vkDestroyShaderModule(context.device, fragment_shader, nullptr);
	vkDestroyShaderModule(context.device, vertex_shader, nullptr);
	return checkResult(result, "vkCreateGraphicsPipelines");
}

} // namespace

bool initialize() {
	const auto& context = graphics::internal::context;
	generateNormals();
	if (!createBuffer(vertices.data(), sizeof(vertices), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
					  vertex_buffer, vertex_allocation) ||
		!createBuffer(indices.data(), sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
					  index_buffer, index_allocation) ||
		!createUniformResources()) {
		shutdown();
		return false;
	}
	const VkPipelineLayoutCreateInfo layout_info = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount = 1,
		.pSetLayouts = &descriptor_layout,
	};
	if (!checkResult(vkCreatePipelineLayout(context.device, &layout_info, nullptr,
											   &pipeline_layout), "vkCreatePipelineLayout") ||
		!createPipeline()) {
		shutdown();
		return false;
	}
	return true;
}

void shutdown() {
	const auto& context = graphics::internal::context;
	checkResult(vkQueueWaitIdle(context.graphics_queue), "vkQueueWaitIdle");
	vkDestroyPipeline(context.device, pipeline, nullptr);
	vkDestroyPipelineLayout(context.device, pipeline_layout, nullptr);
	vkDestroyDescriptorPool(context.device, descriptor_pool, nullptr);
	vkDestroyDescriptorSetLayout(context.device, descriptor_layout, nullptr);
	if (uniform_buffer != VK_NULL_HANDLE) {
		vmaDestroyBuffer(context.allocator, uniform_buffer, uniform_allocation);
	}
	if (index_buffer != VK_NULL_HANDLE) {
		vmaDestroyBuffer(context.allocator, index_buffer, index_allocation);
	}
	if (vertex_buffer != VK_NULL_HANDLE) {
		vmaDestroyBuffer(context.allocator, vertex_buffer, vertex_allocation);
	}
	pipeline = VK_NULL_HANDLE;
	pipeline_layout = VK_NULL_HANDLE;
	index_buffer = vertex_buffer = VK_NULL_HANDLE;
	index_allocation = vertex_allocation = nullptr;
	uniform_buffer = VK_NULL_HANDLE;
	uniform_allocation = nullptr;
	uniform_mapped = nullptr;
	descriptor_pool = VK_NULL_HANDLE;
	descriptor_layout = VK_NULL_HANDLE;
	descriptor_set = VK_NULL_HANDLE;
}

void update([[maybe_unused]] double time) {
	ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize(ImVec2(380, 620), ImGuiCond_FirstUseEver);
	ImGui::Begin("Lab 02 - Camera and lighting");
	ImGui::TextUnformatted("Variant 3: 2.0 x 1.5 x 1.0");
	if (ImGui::CollapsingHeader("Object", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::SliderFloat3("Position", &position.x, -2.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat3("Rotation (deg)", &rotation_degrees.x, -180.0f, 180.0f,
							"%.0f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat3("Scale", &scale.x, 0.2f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (ImGui::Button("Reset")) {
			position = glm::vec3(0.0f);
			rotation_degrees = glm::vec3(0.0f);
			scale = glm::vec3(1.0f);
			projection_type = 0;
		}
	}
	if (ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::Combo("Projection", &projection_type, "Perspective\0Orthographic\0");
		ImGui::SliderFloat3("Camera position", &camera_position.x, -15.0f, 15.0f,
							"%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat("Yaw", &camera_yaw, -180.0f, 180.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat("Pitch", &camera_pitch, -89.0f, 89.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::BeginDisabled(projection_type != 0);
		ImGui::SliderFloat("FOV", &camera_fov, 10.0f, 120.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::EndDisabled();
		if (projection_type != 0) {
			ImGui::SliderFloat("Ortho half height", &ortho_half_height, 0.5f, 8.0f,
							   "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::TextDisabled("FOV is used only in Perspective");
		}
		if (ImGui::Button("Reset Camera")) {
			camera_position = default_camera_position;
			camera_yaw = default_yaw;
			camera_pitch = default_pitch;
			camera_fov = 45.0f;
			ortho_half_height = 2.5f;
		}
	}
	if (ImGui::CollapsingHeader("Directional light", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::SliderFloat3("Direction", &light_direction.x, -1.0f, 1.0f,
							"%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::TextDisabled("Direction follows the light rays");
		if (glm::dot(light_direction, light_direction) < 0.000001f) {
			ImGui::TextDisabled("Zero direction uses (0, -1, 0)");
		}
		ImGui::ColorEdit3("Light color", &light_color.x);
		ImGui::SliderFloat("Light intensity", &light_intensity, 0.0f, 3.0f, "%.2f",
						   ImGuiSliderFlags_AlwaysClamp);
	}
	if (ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::ColorEdit3("Albedo", &albedo.x);
		ImGui::ColorEdit3("Specular color", &specular_color.x);
		ImGui::SliderFloat("Shininess", &shininess, 1.0f, 128.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	}
	if (ImGui::CollapsingHeader("Ambient light", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::ColorEdit3("Ambient color", &ambient_color.x);
		ImGui::SliderFloat("Ambient intensity", &ambient_intensity, 0.0f, 1.0f,
						   "%.2f", ImGuiSliderFlags_AlwaysClamp);
	}
	ImGui::End();
}

void render(const graphics::internal::FrameData& fd) {
	const auto& context = graphics::internal::context;
	const auto extent = context.swapchain_extent;
	const float aspect = static_cast<float>(extent.width) / static_cast<float>(extent.height);
	// К вершине матрицы применяются справа налево.
	glm::mat4 model = glm::translate(glm::mat4(1.0f), position);
	model = glm::rotate(model, glm::radians(rotation_degrees.x), glm::vec3(1, 0, 0));
	model = glm::rotate(model, glm::radians(rotation_degrees.y), glm::vec3(0, 1, 0));
	model = glm::rotate(model, glm::radians(rotation_degrees.z), glm::vec3(0, 0, 1));
	model = glm::scale(model, scale);
	const float yaw = glm::radians(camera_yaw);
	const float pitch = glm::radians(camera_pitch);
	const glm::vec3 camera_direction(std::cos(pitch) * std::cos(yaw), std::sin(pitch),
									 std::cos(pitch) * std::sin(yaw));
	const glm::mat4 view = glm::lookAtRH(camera_position, camera_position + camera_direction,
										  glm::vec3(0, 1, 0));

	// ZO — глубина от 0 до 1.
	glm::mat4 projection;
	if (projection_type == 0) {
		projection = glm::perspectiveRH_ZO(glm::radians(camera_fov), aspect, 0.1f, 100.0f);
	} else {
		projection = glm::orthoRH_ZO(-ortho_half_height * aspect, ortho_half_height * aspect,
									-ortho_half_height, ortho_half_height, 0.1f, 100.0f);
	}
	// Переворачиваем Y для Vulkan.
	projection[1][1] *= -1.0f;
	SceneUniform scene{};
	scene.model = model;
	scene.view_projection = projection * view;
	// Нормаль не должна перекоситься от масштаба по разным осям.
	scene.normal_matrix = glm::mat4(glm::transpose(glm::inverse(glm::mat3(model))));
	scene.camera_position = glm::vec4(camera_position, 1.0f);
	const float direction_length = glm::length(light_direction);
	scene.light_direction = glm::vec4(direction_length > 0.001f ? light_direction / direction_length
																 : glm::vec3(0, -1, 0), 0.0f);
	scene.light_color_intensity = glm::vec4(light_color, light_intensity);
	scene.ambient_color_intensity = glm::vec4(ambient_color, ambient_intensity);
	scene.albedo = glm::vec4(albedo, 1.0f);
	scene.specular_shininess = glm::vec4(specular_color, shininess);
	// prepare() уже дождался GPU, теперь можно трогать общий UBO.
	std::memcpy(uniform_mapped, &scene, sizeof(scene));
	const bool uploaded = checkResult(vmaFlushAllocation(context.allocator, uniform_allocation,
															 0, sizeof(scene)), "vmaFlushAllocation");

	vkResetCommandBuffer(fd.command_buffer, 0);
	const VkCommandBufferBeginInfo begin = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	vkBeginCommandBuffer(fd.command_buffer, &begin);

	const VkClearValue clear_values[] = {
		{ .color = { .float32 = { 0.08f, 0.08f, 0.10f, 1.0f } } },
		{ .depthStencil = { 1.0f, 0 } },
	};
	const VkRenderPassBeginInfo render_pass = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = context.render_pass,
		.framebuffer = fd.framebuffer,
		.renderArea = { .extent = context.swapchain_extent },
		.clearValueCount = sizeof(clear_values) / sizeof(clear_values[0]),
		.pClearValues = clear_values,
	};
	vkCmdBeginRenderPass(fd.command_buffer, &render_pass, VK_SUBPASS_CONTENTS_INLINE);
	const VkViewport viewport = {
		.width = static_cast<float>(extent.width),
		.height = static_cast<float>(extent.height),
		.minDepth = 0.0f,
		.maxDepth = 1.0f,
	};
	const VkRect2D scissor = { .extent = extent };
	vkCmdSetViewport(fd.command_buffer, 0, 1, &viewport);
	vkCmdSetScissor(fd.command_buffer, 0, 1, &scissor);
	if (uploaded) {
		vkCmdBindPipeline(fd.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
		const VkDeviceSize offset = 0;
		vkCmdBindVertexBuffers(fd.command_buffer, 0, 1, &vertex_buffer, &offset);
		vkCmdBindIndexBuffer(fd.command_buffer, index_buffer, 0, VK_INDEX_TYPE_UINT16);
		vkCmdBindDescriptorSets(fd.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
								0, 1, &descriptor_set, 0, nullptr);
		vkCmdDrawIndexed(fd.command_buffer, static_cast<uint32_t>(indices.size()), 1, 0, 0, 0);
	}
	vkCmdEndRenderPass(fd.command_buffer);
	vkEndCommandBuffer(fd.command_buffer);
}

} // namespace application
