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

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>

namespace application {
namespace {

struct Vertex {
	glm::vec3 position;
	glm::vec3 normal{};
	glm::vec2 uv{};
};

// В std140 проще держать параметры блоками по 16 байт.
struct alignas(16) SceneUniform {
	glm::mat4 model;
	glm::mat4 view_projection;
	glm::mat4 normal_matrix;
	glm::mat4 light_view_projection;
	glm::vec4 camera_position;
	glm::vec4 light_direction;
	glm::vec4 light_color_intensity;
	glm::vec4 ambient_color_intensity;
	glm::vec4 albedo;
	glm::vec4 specular_shininess;
	glm::vec4 shadow_parameters;
};

static_assert(sizeof(glm::mat4) == 64 && sizeof(glm::vec4) == 16);
static_assert(offsetof(SceneUniform, camera_position) == 256);
static_assert(offsetof(SceneUniform, specular_shininess) == 336);
static_assert(offsetof(SceneUniform, shadow_parameters) == 352);
static_assert(sizeof(SceneUniform) == 368);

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

// На каждой грани свой квадрат UV и своя нормаль.
std::array<Vertex, 28> vertices = {{
	{ corners[0] }, { corners[3] }, { corners[2] }, { corners[1] },
	{ corners[4] }, { corners[5] }, { corners[6] }, { corners[7] },
	{ corners[0] }, { corners[4] }, { corners[7] }, { corners[3] },
	{ corners[1] }, { corners[2] }, { corners[6] }, { corners[5] },
	{ corners[0] }, { corners[1] }, { corners[5] }, { corners[4] },
	{ corners[3] }, { corners[7] }, { corners[6] }, { corners[2] },
	{ { -5.0f, -0.75f, -5.0f } }, { { -5.0f, -0.75f, 5.0f } },
	{ {  5.0f, -0.75f,  5.0f } }, { {  5.0f, -0.75f, -5.0f } },
}};

constexpr uint32_t box_index_count = 36;
constexpr uint32_t floor_index_count = 6;
constexpr uint32_t model_count = 2;

constexpr std::array<uint16_t, 42> indices = {
	 0,  1,  2,   0,  2,  3, // -Z
	 4,  5,  6,   4,  6,  7, // +Z
	 8,  9, 10,   8, 10, 11, // -X
	12, 13, 14,  12, 14, 15, // +X
	16, 17, 18,  16, 18, 19, // -Y
	20, 21, 22,  20, 22, 23, // +Y
	24, 25, 26,  24, 26, 27,
};

VkBuffer vertex_buffer = VK_NULL_HANDLE;
VkBuffer index_buffer = VK_NULL_HANDLE;
VmaAllocation vertex_allocation = nullptr;
VmaAllocation index_allocation = nullptr;
VkBuffer uniform_buffer = VK_NULL_HANDLE;
VmaAllocation uniform_allocation = nullptr;
void* uniform_mapped = nullptr;
VkDeviceSize uniform_stride = 0;
VkImage texture_image = VK_NULL_HANDLE;
VmaAllocation texture_allocation = nullptr;
VkImageView texture_view = VK_NULL_HANDLE;
VkSampler texture_sampler = VK_NULL_HANDLE;
VkDescriptorSetLayout descriptor_layout = VK_NULL_HANDLE;
VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
VkPipeline pipeline = VK_NULL_HANDLE;
constexpr uint32_t shadow_size = 1024;
VkFormat shadow_format = VK_FORMAT_UNDEFINED;
VkImage shadow_image = VK_NULL_HANDLE;
VmaAllocation shadow_allocation = nullptr;
VkImageView shadow_view = VK_NULL_HANDLE;
VkSampler shadow_sampler = VK_NULL_HANDLE;
VkPipeline shadow_pipeline = VK_NULL_HANDLE;
bool shadow_initialized = false;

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

glm::vec3 light_direction(-0.7f, -1.0f, 0.6f);
glm::vec3 light_color(1.0f);
float light_intensity = 1.0f;
glm::vec3 ambient_color(1.0f);
float ambient_intensity = 0.15f;
glm::vec3 albedo(1.0f);
glm::vec3 specular_color(0.5f);
float shininess = 32.0f;
float shadow_coverage = 6.0f;
float shadow_bias = 0.0008f;

void generateNormalsAndUV() {
	const std::array<glm::vec2, 4> face_uv = {{ { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } }};
	for (size_t face = 0; face < vertices.size(); face += 4) {
		const glm::vec3 edge1 = vertices[face + 1].position - vertices[face].position;
		const glm::vec3 edge2 = vertices[face + 2].position - vertices[face].position;
		const glm::vec3 normal = glm::normalize(glm::cross(edge1, edge2));
		for (size_t corner = 0; corner < 4; ++corner) {
			vertices[face + corner].normal = normal;
			vertices[face + corner].uv = face_uv[corner];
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

bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
				  VkBuffer& buffer, VmaAllocation& allocation, void** mapped_data = nullptr) {
	const auto& context = graphics::internal::context;
	const VkBufferCreateInfo buffer_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = size,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	VmaAllocationCreateInfo allocation_info{};
	// С mapped_data нужен доступ с CPU, иначе оставляем буфер на GPU.
	if (mapped_data != nullptr) {
		allocation_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
		allocation_info.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		allocation_info.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
								VMA_ALLOCATION_CREATE_MAPPED_BIT;
	} else {
		allocation_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		allocation_info.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	}
	VmaAllocationInfo mapped{};
	if (!checkResult(vmaCreateBuffer(context.allocator, &buffer_info, &allocation_info,
									 &buffer, &allocation, &mapped), "vmaCreateBuffer")) {
		return false;
	}
	if (mapped_data != nullptr) {
		*mapped_data = mapped.pMappedData;
	}
	return true;
}

bool beginUpload(VkCommandPool& pool, VkCommandBuffer& command_buffer) {
	const auto& context = graphics::internal::context;
	const VkCommandPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
		.queueFamilyIndex = context.graphics_queue_index,
	};
	if (!checkResult(vkCreateCommandPool(context.device, &pool_info, nullptr, &pool),
					 "vkCreateCommandPool")) {
		return false;
	}
	const VkCommandBufferAllocateInfo allocate_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = pool,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
		.commandBufferCount = 1,
	};
	const VkCommandBufferBeginInfo begin_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	if (!checkResult(vkAllocateCommandBuffers(context.device, &allocate_info, &command_buffer),
					 "vkAllocateCommandBuffers") ||
		!checkResult(vkBeginCommandBuffer(command_buffer, &begin_info), "vkBeginCommandBuffer")) {
		vkDestroyCommandPool(context.device, pool, nullptr);
		return false;
	}
	return true;
}

bool finishUpload(VkCommandPool pool, VkCommandBuffer command_buffer) {
	const auto& context = graphics::internal::context;
	const VkSubmitInfo submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.commandBufferCount = 1,
		.pCommandBuffers = &command_buffer,
	};
	bool result = checkResult(vkEndCommandBuffer(command_buffer), "vkEndCommandBuffer") &&
		checkResult(vkQueueSubmit(context.graphics_queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
	if (result) {
		// Грузим один раз, staging можно удалить только после копирования.
		result = checkResult(vkQueueWaitIdle(context.graphics_queue), "vkQueueWaitIdle");
	}
	vkDestroyCommandPool(context.device, pool, nullptr);
	return result;
}

bool createGeometryBuffers() {
	const auto& context = graphics::internal::context;
	if (!createBuffer(sizeof(vertices), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					  vertex_buffer, vertex_allocation) ||
		!createBuffer(sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					  index_buffer, index_allocation)) {
		return false;
	}
	VkBuffer staging = VK_NULL_HANDLE;
	VmaAllocation staging_allocation = nullptr;
	void* mapped = nullptr;
	const VkDeviceSize size = sizeof(vertices) + sizeof(indices);
	if (!createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, staging_allocation, &mapped)) {
		return false;
	}
	std::memcpy(mapped, vertices.data(), sizeof(vertices));
	std::memcpy(static_cast<char*>(mapped) + sizeof(vertices), indices.data(), sizeof(indices));
	bool result = checkResult(vmaFlushAllocation(context.allocator, staging_allocation, 0, size),
							  "vmaFlushAllocation");
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBuffer command_buffer = VK_NULL_HANDLE;
	if (result) {
		result = beginUpload(pool, command_buffer);
	}
	if (result) {
		const VkBufferCopy vertex_copy = { .size = sizeof(vertices) };
		const VkBufferCopy index_copy = { .srcOffset = sizeof(vertices), .size = sizeof(indices) };
		vkCmdCopyBuffer(command_buffer, staging, vertex_buffer, 1, &vertex_copy);
		vkCmdCopyBuffer(command_buffer, staging, index_buffer, 1, &index_copy);
		const VkMemoryBarrier barrier = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT,
		};
		vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
							 VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
		result = finishUpload(pool, command_buffer);
	}
	vmaDestroyBuffer(context.allocator, staging, staging_allocation);
	if (result) {
		VkMemoryPropertyFlags vertex_flags = 0, index_flags = 0;
		vmaGetAllocationMemoryProperties(context.allocator, vertex_allocation, &vertex_flags);
		vmaGetAllocationMemoryProperties(context.allocator, index_allocation, &index_flags);
		std::cout << "Geometry uploaded through staging; memory flags: vertex=" << vertex_flags
				  << ", index=" << index_flags << '\n';
	}
	return result;
}

bool createTexture() {
	const auto& context = graphics::internal::context;
	const char* path = "assets/tiles.png";
	int width = 0, height = 0, channels = 0;
	stbi_uc* pixels = stbi_load(path, &width, &height, &channels, STBI_rgb_alpha);
	if (pixels == nullptr) {
		std::cerr << "Cannot load texture " << path << ": " << stbi_failure_reason() << '\n';
		return false;
	}
	VkPhysicalDeviceProperties properties{};
	vkGetPhysicalDeviceProperties(context.physical_device, &properties);
	if (width <= 0 || height <= 0 ||
		static_cast<uint32_t>(width) > properties.limits.maxImageDimension2D ||
		static_cast<uint32_t>(height) > properties.limits.maxImageDimension2D) {
		std::cerr << "Texture dimensions are not supported\n";
		stbi_image_free(pixels);
		return false;
	}
	const VkFormat format = VK_FORMAT_R8G8B8A8_SRGB;
	VkFormatProperties format_properties{};
	vkGetPhysicalDeviceFormatProperties(context.physical_device, format, &format_properties);
	const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	if ((format_properties.optimalTilingFeatures & required) != required) {
		std::cerr << "RGBA8 sRGB texture format is not supported\n";
		stbi_image_free(pixels);
		return false;
	}
	const VkDeviceSize size = static_cast<VkDeviceSize>(width) * height * 4;
	VkBuffer staging = VK_NULL_HANDLE;
	VmaAllocation staging_allocation = nullptr;
	void* mapped = nullptr;
	if (!createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, staging_allocation, &mapped)) {
		stbi_image_free(pixels);
		return false;
	}
	std::memcpy(mapped, pixels, static_cast<size_t>(size));
	stbi_image_free(pixels);
	bool result = checkResult(vmaFlushAllocation(context.allocator, staging_allocation, 0, size),
							  "vmaFlushAllocation");
	const VkImageCreateInfo image_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = format,
		.extent = { static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	const VmaAllocationCreateInfo allocation_info = {
		.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
		.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	};
	if (result) {
		result = checkResult(vmaCreateImage(context.allocator, &image_info, &allocation_info,
										  &texture_image, &texture_allocation, nullptr), "vmaCreateImage");
	}
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBuffer command_buffer = VK_NULL_HANDLE;
	const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	if (result) {
		result = beginUpload(pool, command_buffer);
	}
	if (result) {
		VkImageMemoryBarrier barrier = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = texture_image,
			.subresourceRange = range,
		};
		vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
							 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		const VkBufferImageCopy copy = {
			.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.imageExtent = image_info.extent,
		};
		vkCmdCopyBufferToImage(command_buffer, staging, texture_image,
							   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
		// После transfer картинку читает fragment shader.
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
							 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		result = finishUpload(pool, command_buffer);
	}
	vmaDestroyBuffer(context.allocator, staging, staging_allocation);
	if (!result) {
		return false;
	}
	const VkImageViewCreateInfo view_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = texture_image,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = format,
		.subresourceRange = range,
	};
	const VkSamplerCreateInfo sampler_info = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = VK_FILTER_LINEAR,
		.minFilter = VK_FILTER_LINEAR,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.maxLod = 0.0f,
	};
	if (!checkResult(vkCreateImageView(context.device, &view_info, nullptr, &texture_view),
					 "vkCreateImageView") ||
		!checkResult(vkCreateSampler(context.device, &sampler_info, nullptr, &texture_sampler),
					 "vkCreateSampler")) {
		return false;
	}
	VkMemoryPropertyFlags flags = 0;
	vmaGetAllocationMemoryProperties(context.allocator, texture_allocation, &flags);
	std::cout << "Loaded " << path << ": " << width << 'x' << height
			  << ", GPU image memory flags=" << flags << '\n';
	return true;
}

bool createShadowResources() {
	const auto& context = graphics::internal::context;
	const VkFormat candidates[] = { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM };
	const VkFormatFeatureFlags2 required = VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT |
		VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;
	const VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	for (VkFormat format : candidates) {
		VkFormatProperties3 format_properties = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
		VkFormatProperties2 properties = {
			.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
			.pNext = &format_properties,
		};
		vkGetPhysicalDeviceFormatProperties2(context.physical_device, format, &properties);
		VkImageFormatProperties image_properties{};
		if ((format_properties.optimalTilingFeatures & required) == required &&
			vkGetPhysicalDeviceImageFormatProperties(context.physical_device, format, VK_IMAGE_TYPE_2D,
				VK_IMAGE_TILING_OPTIMAL, usage, 0, &image_properties) == VK_SUCCESS &&
			image_properties.maxExtent.width >= shadow_size &&
			image_properties.maxExtent.height >= shadow_size &&
			(image_properties.sampleCounts & VK_SAMPLE_COUNT_1_BIT)) {
			shadow_format = format;
			break;
		}
	}
	if (shadow_format == VK_FORMAT_UNDEFINED) {
		std::cerr << "No depth format for sampled shadow map\n";
		return false;
	}
	const VkImageCreateInfo image_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = shadow_format,
		.extent = { shadow_size, shadow_size, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	const VmaAllocationCreateInfo allocation_info = {
		.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
		.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	};
	if (!checkResult(vmaCreateImage(context.allocator, &image_info, &allocation_info,
									  &shadow_image, &shadow_allocation, nullptr), "vmaCreateImage (shadow)")) {
		return false;
	}
	const VkImageViewCreateInfo view_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = shadow_image,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = shadow_format,
		.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
	};
	const VkSamplerCreateInfo sampler_info = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = VK_FILTER_NEAREST,
		.minFilter = VK_FILTER_NEAREST,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.compareEnable = VK_TRUE,
		.compareOp = VK_COMPARE_OP_LESS,
		.maxLod = 0.0f,
	};
	if (!checkResult(vkCreateImageView(context.device, &view_info, nullptr, &shadow_view),
					 "vkCreateImageView (shadow)") ||
		!checkResult(vkCreateSampler(context.device, &sampler_info, nullptr, &shadow_sampler),
					 "vkCreateSampler (shadow)")) {
		return false;
	}
	VkMemoryPropertyFlags flags = 0;
	vmaGetAllocationMemoryProperties(context.allocator, shadow_allocation, &flags);
	std::cout << "Shadow map: " << shadow_size << 'x' << shadow_size << ", "
			  << (shadow_format == VK_FORMAT_D32_SFLOAT ? "D32_SFLOAT" : "D16_UNORM")
			  << ", memory flags=" << flags << "; immutable sampler, LESS, NEAREST\n";
	return true;
}

bool createUniformResources() {
	const auto& context = graphics::internal::context;
	VkPhysicalDeviceProperties properties{};
	vkGetPhysicalDeviceProperties(context.physical_device, &properties);
	const VkDeviceSize alignment = properties.limits.minUniformBufferOffsetAlignment;
	// Шаг между моделями округляем до alignment устройства.
	uniform_stride = ((sizeof(SceneUniform) + alignment - 1) / alignment) * alignment;
	if (!createBuffer(uniform_stride * model_count, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
					  uniform_buffer, uniform_allocation, &uniform_mapped)) {
		return false;
	}
	const VkDescriptorSetLayoutBinding bindings[] = {
		{ .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
		  .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT },
		{ .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		  .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
		// У MoltenVK сравнивающий sampler проще закрепить в layout.
		{ .binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		  .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
		  .pImmutableSamplers = &shadow_sampler },
	};
	const VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 3,
		.pBindings = bindings,
	};
	if (!checkResult(vkCreateDescriptorSetLayout(context.device, &layout_info, nullptr,
												   &descriptor_layout), "vkCreateDescriptorSetLayout")) {
		return false;
	}
	const VkDescriptorPoolSize pool_sizes[] = {
		{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1 },
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 },
	};
	const VkDescriptorPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets = 1,
		.poolSizeCount = 2,
		.pPoolSizes = pool_sizes,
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
	const VkDescriptorImageInfo image_info = {
		.sampler = texture_sampler,
		.imageView = texture_view,
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	};
	const VkDescriptorImageInfo shadow_info = {
		.imageView = shadow_view,
		.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
	};
	const VkWriteDescriptorSet writes[] = {
		{ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptor_set,
		  .dstBinding = 0, .descriptorCount = 1,
		  .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &buffer_info },
		{ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptor_set,
		  .dstBinding = 1, .descriptorCount = 1,
		  .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &image_info },
		{ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptor_set,
		  .dstBinding = 2, .descriptorCount = 1,
		  .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &shadow_info },
	};
	vkUpdateDescriptorSets(context.device, 3, writes, 0, nullptr);
	std::cout << "Dynamic UBO: size=" << sizeof(SceneUniform) << ", alignment=" << alignment
			  << ", stride=" << uniform_stride << ", model count=" << model_count << '\n';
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

bool createPipeline(bool for_shadow) {
	const auto& context = graphics::internal::context;
	VkShaderModule vertex_shader = VK_NULL_HANDLE;
	VkShaderModule fragment_shader = VK_NULL_HANDLE;
	if (!loadShader(for_shadow ? "shaders/shadow.vert.spv" : "shaders/box.vert.spv", vertex_shader)) {
		return false;
	}
	if (!for_shadow && !loadShader("shaders/box.frag.spv", fragment_shader)) {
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
		  .offset = offsetof(Vertex, normal) },
		{ .location = 2, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT,
		  .offset = offsetof(Vertex, uv) },
	};
	const VkPipelineVertexInputStateCreateInfo vertex_input = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.vertexBindingDescriptionCount = 1,
		.pVertexBindingDescriptions = &binding,
		.vertexAttributeDescriptionCount = for_shadow ? 1u : 3u,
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
		.attachmentCount = for_shadow ? 0u : 1u,
		.pAttachments = for_shadow ? nullptr : &color_attachment,
	};
	const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	const VkPipelineDynamicStateCreateInfo dynamic = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.dynamicStateCount = 2,
		.pDynamicStates = dynamic_states,
	};
	const VkPipelineRenderingCreateInfo rendering_info = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
		.depthAttachmentFormat = shadow_format,
	};
	const VkGraphicsPipelineCreateInfo pipeline_info = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.pNext = for_shadow ? &rendering_info : nullptr,
		.stageCount = for_shadow ? 1u : 2u,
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
		.renderPass = for_shadow ? VK_NULL_HANDLE : context.render_pass,
		.subpass = 0,
	};
	const VkResult result = vkCreateGraphicsPipelines(context.device, VK_NULL_HANDLE, 1,
													 &pipeline_info, nullptr, for_shadow ? &shadow_pipeline : &pipeline);
	// Модули уже можно освободить.
	vkDestroyShaderModule(context.device, fragment_shader, nullptr);
	vkDestroyShaderModule(context.device, vertex_shader, nullptr);
	return checkResult(result, "vkCreateGraphicsPipelines");
}

void recordShadowPass(VkCommandBuffer command_buffer) {
	const VkPipelineStageFlags depth_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
		VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	VkImageMemoryBarrier barrier = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = shadow_initialized ? VK_ACCESS_SHADER_READ_BIT : 0u,
		.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
		.oldLayout = shadow_initialized ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.image = shadow_image,
		.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
	};
	vkCmdPipelineBarrier(command_buffer,
		shadow_initialized ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		depth_stages, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	const VkRenderingAttachmentInfo depth_attachment = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
		.imageView = shadow_view,
		.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.clearValue = { .depthStencil = { 1.0f, 0 } },
	};
	const VkRenderingInfo rendering_info = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
		.renderArea = { .extent = { shadow_size, shadow_size } },
		.layerCount = 1,
		.pDepthAttachment = &depth_attachment,
	};
	vkCmdBeginRendering(command_buffer, &rendering_info);
	const VkViewport viewport = {
		.width = static_cast<float>(shadow_size),
		.height = static_cast<float>(shadow_size),
		.minDepth = 0.0f,
		.maxDepth = 1.0f,
	};
	const VkRect2D scissor = { .extent = { shadow_size, shadow_size } };
	vkCmdSetViewport(command_buffer, 0, 1, &viewport);
	vkCmdSetScissor(command_buffer, 0, 1, &scissor);
	vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_pipeline);
	const VkDeviceSize offset = 0;
	vkCmdBindVertexBuffers(command_buffer, 0, 1, &vertex_buffer, &offset);
	vkCmdBindIndexBuffer(command_buffer, index_buffer, 0, VK_INDEX_TYPE_UINT16);
	const uint32_t dynamic_offset = 0;
	vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
							0, 1, &descriptor_set, 1, &dynamic_offset);
	vkCmdDrawIndexed(command_buffer, box_index_count, 1, 0, 0, 0);
	vkCmdEndRendering(command_buffer);
	// Сначала закончили писать depth, теперь её можно читать в основном проходе.
	barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	vkCmdPipelineBarrier(command_buffer, depth_stages, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
						 0, 0, nullptr, 0, nullptr, 1, &barrier);
	shadow_initialized = true;
}

} // namespace

bool initialize() {
	const auto& context = graphics::internal::context;
	generateNormalsAndUV();
	if (!createGeometryBuffers() || !createTexture() || !createShadowResources() ||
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
		!createPipeline(false) || !createPipeline(true)) {
		shutdown();
		return false;
	}
	return true;
}

void shutdown() {
	const auto& context = graphics::internal::context;
	checkResult(vkQueueWaitIdle(context.graphics_queue), "vkQueueWaitIdle");
	vkDestroyPipeline(context.device, pipeline, nullptr);
	vkDestroyPipeline(context.device, shadow_pipeline, nullptr);
	vkDestroyPipelineLayout(context.device, pipeline_layout, nullptr);
	vkDestroyDescriptorPool(context.device, descriptor_pool, nullptr);
	vkDestroyDescriptorSetLayout(context.device, descriptor_layout, nullptr);
	vkDestroySampler(context.device, shadow_sampler, nullptr);
	vkDestroyImageView(context.device, shadow_view, nullptr);
	if (shadow_image != VK_NULL_HANDLE) {
		vmaDestroyImage(context.allocator, shadow_image, shadow_allocation);
	}
	vkDestroySampler(context.device, texture_sampler, nullptr);
	vkDestroyImageView(context.device, texture_view, nullptr);
	if (texture_image != VK_NULL_HANDLE) {
		vmaDestroyImage(context.allocator, texture_image, texture_allocation);
	}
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
	shadow_pipeline = VK_NULL_HANDLE;
	shadow_sampler = VK_NULL_HANDLE;
	shadow_view = VK_NULL_HANDLE;
	shadow_image = VK_NULL_HANDLE;
	shadow_allocation = nullptr;
	shadow_format = VK_FORMAT_UNDEFINED;
	shadow_initialized = false;
	pipeline_layout = VK_NULL_HANDLE;
	index_buffer = vertex_buffer = VK_NULL_HANDLE;
	index_allocation = vertex_allocation = nullptr;
	uniform_buffer = VK_NULL_HANDLE;
	uniform_allocation = nullptr;
	uniform_mapped = nullptr;
	uniform_stride = 0;
	texture_image = VK_NULL_HANDLE;
	texture_allocation = nullptr;
	texture_view = VK_NULL_HANDLE;
	texture_sampler = VK_NULL_HANDLE;
	descriptor_pool = VK_NULL_HANDLE;
	descriptor_layout = VK_NULL_HANDLE;
	descriptor_set = VK_NULL_HANDLE;
}

void update([[maybe_unused]] double time) {
	ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize(ImVec2(380, 620), ImGuiCond_FirstUseEver);
	ImGui::Begin("Lab 04 - Shadow mapping");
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
	if (ImGui::CollapsingHeader("Shadows", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::SliderFloat("Shadow coverage", &shadow_coverage, 1.0f, 10.0f, "%.1f",
						   ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat("Depth bias", &shadow_bias, 0.0f, 0.01f, "%.4f",
						   ImGuiSliderFlags_AlwaysClamp);
	}
	if (ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::ColorEdit3("Albedo tint", &albedo.x);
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
	const glm::vec3 sun_direction(scene.light_direction);
	// При вертикальном солнце обычный up параллелен направлению взгляда.
	const glm::vec3 light_up = std::abs(sun_direction.y) > 0.99f ? glm::vec3(0, 0, 1)
																	: glm::vec3(0, 1, 0);
	const glm::mat4 light_view = glm::lookAtRH(-sun_direction * 12.0f, glm::vec3(0), light_up);
	glm::mat4 light_projection = glm::orthoRH_ZO(-shadow_coverage, shadow_coverage,
												  -shadow_coverage, shadow_coverage, 0.1f, 30.0f);
	light_projection[1][1] *= -1.0f;
	scene.light_view_projection = light_projection * light_view;
	scene.shadow_parameters = glm::vec4(shadow_bias, 0, 0, 0);
	SceneUniform floor_scene = scene;
	floor_scene.model = glm::mat4(1.0f);
	floor_scene.normal_matrix = glm::mat4(1.0f);
	// w=0 оставляет полу однотонный цвет, у фигуры w=1 и PNG.
	floor_scene.albedo = glm::vec4(0.7f, 0.7f, 0.7f, 0.0f);
	floor_scene.specular_shininess = glm::vec4(0, 0, 0, 32);
	// prepare() уже дождался GPU, теперь можно трогать общий UBO.
	std::memcpy(uniform_mapped, &scene, sizeof(scene));
	std::memcpy(static_cast<char*>(uniform_mapped) + uniform_stride, &floor_scene, sizeof(floor_scene));
	const bool uploaded = checkResult(vmaFlushAllocation(context.allocator, uniform_allocation,
															 0, uniform_stride * model_count), "vmaFlushAllocation");

	vkResetCommandBuffer(fd.command_buffer, 0);
	const VkCommandBufferBeginInfo begin = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	vkBeginCommandBuffer(fd.command_buffer, &begin);
	if (uploaded) {
		recordShadowPass(fd.command_buffer);
	}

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
		for (uint32_t model = 0; model < model_count; ++model) {
			const uint32_t dynamic_offset = static_cast<uint32_t>(model * uniform_stride);
			vkCmdBindDescriptorSets(fd.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
									0, 1, &descriptor_set, 1, &dynamic_offset);
			vkCmdDrawIndexed(fd.command_buffer, model == 0 ? box_index_count : floor_index_count,
							 1, model == 0 ? 0 : box_index_count, 0, 0);
		}
	}
	vkCmdEndRenderPass(fd.command_buffer);
	vkEndCommandBuffer(fd.command_buffer);
}

} // namespace application
