// Loads a Turnip driver directly (no Vulkan loader) and prints the GPU name.
// Usage: vk_probe /tmp/libvulkan_freedreno.so
#include <dlfcn.h>
#include <stdio.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

int main(int argc, char **argv) {
  if (argc != 2) { fprintf(stderr, "usage: vk_probe <driver.so>\n"); return 2; }
  void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "FAIL load: %s\n", dlerror()); return 1; }
  PFN_vkGetInstanceProcAddr get =
      (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
  if (!get) { fprintf(stderr, "FAIL: no vk_icdGetInstanceProcAddr\n"); return 1; }

  PFN_vkCreateInstance create = (PFN_vkCreateInstance)get(NULL, "vkCreateInstance");
  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                           .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &app};
  VkInstance instance;
  VkResult result = create ? create(&info, NULL, &instance) : VK_ERROR_INITIALIZATION_FAILED;
  if (result != VK_SUCCESS) { fprintf(stderr, "FAIL vkCreateInstance: %d\n", result); return 1; }

  PFN_vkEnumeratePhysicalDevices list =
      (PFN_vkEnumeratePhysicalDevices)get(instance, "vkEnumeratePhysicalDevices");
  PFN_vkGetPhysicalDeviceProperties props =
      (PFN_vkGetPhysicalDeviceProperties)get(instance, "vkGetPhysicalDeviceProperties");
  VkPhysicalDevice gpus[4];
  uint32_t count = 4;
  result = list(instance, &count, gpus);
  if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !count) {
    fprintf(stderr, "FAIL: no GPU found (result %d)\n", result);
    return 1;
  }
  for (uint32_t i = 0; i < count; ++i) {
    VkPhysicalDeviceProperties p;
    props(gpus[i], &p);
    printf("OK: %s\n", p.deviceName);
  }
  return 0;
}
