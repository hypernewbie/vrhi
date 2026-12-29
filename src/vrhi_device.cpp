/*
    -- Vrhi --

    Copyright 2026 UAA Software

    Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
    associated documentation files (the "Software"), to deal in the Software without restriction,
    including without limitation the rights to use, copy, modify, merge, publish, distribute,
    sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all copies or substantial
    portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
    NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
    NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
    OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
    CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#include "vrhi_internal.h"
#include "vrhi_utils.h"
#include "vrhi_backend.h"
#include "vrhi_null.h"
#include "renderdoc_app.h"

#include <nvrhi/validation.h>
#include <nvrhi/vulkan.h>
#include <vk-bootstrap/VkBootstrap.h>
#include <komihash/komihash.h>
#include <memory>

#ifdef __linux__
#include <dlfcn.h>
#endif

#ifdef __APPLE__
#include <vulkan/vulkan_metal.h>
extern "C" void* vhGetMetalLayerFromNSView( void* viewPtr );
extern "C" bool vhMetalSupportsShader16( void* devicePtr );
extern "C" bool vhMetalHasArgumentBufferTier2( void* devicePtr );
#endif

std::unique_ptr< vkb::Device > g_vulkanBDevice;
void vhPSOCacheShutdown();

// Swapchain Globals
std::unordered_map< vhSwapchainID, vhSwapchain > g_vhSwapchains;
vhSwapchainID g_vhPrimarySwapchain = VRHI_INVALID_SWAPCHAIN;
vhSwapchainID g_vhNextSwapchainID = 1;

bool g_vhMemoryBudgetEnabled = false;
bool g_vhPresentWaitEnabled = false;
std::atomic<uint64_t> g_vhDrawCallsAccumulator = 0;
std::atomic<uint64_t> g_vhDispatchCallsAccumulator = 0;
std::atomic<uint64_t> g_vhFrameCount = 0;
vhRenderStats g_vhLastFrameStats = {};
vhDeviceInfo g_vhDeviceInfo = {};

// One ring per timer ID. A segment is the part of the interval recorded on one graphics list.
struct vhTimerQuery
{
    struct Segment
    {
        nvrhi::TimerQueryHandle timers[VRHI_MAX_FRAMES_INFLIGHT];
        VkQueryPool pool = VK_NULL_HANDLE;
    };

    struct Sample
    {
        vhGPUStats stats;
        uint32_t segments = 0;
        bool submitted = false;
        bool discard = false;
        bool resolved = false;
    };

    std::vector< Segment > segments;
    Sample samples[VRHI_MAX_FRAMES_INFLIGHT];
    nvrhi::EventQueryHandle completion[VRHI_MAX_FRAMES_INFLIGHT];
    uint32_t head = 0;
    uint32_t count = 0;
    float lastQueryTime = 0.0f;
    bool skipEnd = false;
};

// std::unordered_map keeps the addresses held by open scopes stable across rehashes.
static std::unordered_map< vhTimerID, vhTimerQuery > s_timerQueries;
std::vector< vhTimerScope > g_vhTimerScopes;

static VkSurfaceKHR vhCreateSurface( VkInstance instance, void* windowHandle, void* displayHandle,
    bool headless, bool linuxUseWayland, bool macOSWindowIsNSView, bool quiet )
{
    if ( headless || !windowHandle ) return VK_NULL_HANDLE;
    if ( !quiet ) VRHI_LOG( "    Creating Surface from Window Handle...\n" );
    VkSurfaceKHR surface = VK_NULL_HANDLE;
#if defined(_WIN32)
    VkWin32SurfaceCreateInfoKHR sci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    sci.hinstance = GetModuleHandle( NULL );
    sci.hwnd = ( HWND ) windowHandle;
    if ( vkCreateWin32SurfaceKHR( instance, &sci, nullptr, &surface ) != VK_SUCCESS )
    {
        VRHI_LOG( "Failed to create Win32 surface\n" );
        return VK_NULL_HANDLE;
    }
#elif defined(VK_USE_PLATFORM_XLIB_KHR)
    if ( linuxUseWayland )
    {
        VkWaylandSurfaceCreateInfoKHR sci = { VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR };
        sci.display = ( struct wl_display* ) displayHandle;
        sci.surface = ( struct wl_surface* ) windowHandle;
        if ( vkCreateWaylandSurfaceKHR( instance, &sci, nullptr, &surface ) != VK_SUCCESS )
        {
            VRHI_LOG( "Failed to create Wayland surface\n" );
            return VK_NULL_HANDLE;
        }
    }
    else
    {
        VkXlibSurfaceCreateInfoKHR sci = { VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR };
        sci.dpy = ( Display* ) displayHandle;
        sci.window = ( Window ) windowHandle;
        if ( vkCreateXlibSurfaceKHR( instance, &sci, nullptr, &surface ) != VK_SUCCESS )
        {
            VRHI_LOG( "Failed to create Xlib surface\n" );
            return VK_NULL_HANDLE;
        }
    }
#elif defined(__APPLE__)
    const CAMetalLayer* metalLayer = macOSWindowIsNSView
        ? ( const CAMetalLayer* ) vhGetMetalLayerFromNSView( windowHandle )
        : ( const CAMetalLayer* ) windowHandle;
    VkMetalSurfaceCreateInfoEXT sci = { VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT };
    sci.pLayer = metalLayer;
    if ( vkCreateMetalSurfaceEXT( instance, &sci, nullptr, &surface ) != VK_SUCCESS )
    {
        VRHI_LOG( "Failed to create Metal surface\n" );
        return VK_NULL_HANDLE;
    }
#endif
    return surface;
}

class vhVK_MessageCallback : public nvrhi::IMessageCallback
{
public:
    void message( nvrhi::MessageSeverity severity, const char* messageText ) override
    {
        if ( severity >= nvrhi::MessageSeverity::Error )
        {
            VRHI_ERR( "[NVRHI] %s\n", messageText );
        }
        else
        {
            VRHI_LOG( "[NVRHI] %s\n", messageText );
        }
    }
} static g_vhVKMessageCallback;

static VKAPI_ATTR VkBool32 VKAPI_CALL vhVKDebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT s,
    VkDebugUtilsMessageTypeFlagsEXT t,
    const VkDebugUtilsMessengerCallbackDataEXT* pData,
    void* pUser )
{
    if ( s >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT )
    {
        bool isLoaderNoise = strstr( pData->pMessage, "loader_icd_scan" ) != nullptr || strstr( pData->pMessage, "dlopen" ) != nullptr;
        bool isVertexNoise = strstr( pData->pMessage, "Vertex attribute is not consumed by vertex shader" ) != nullptr;
        if ( isLoaderNoise || isVertexNoise )
            VRHI_LOG( "[VULKAN] %s\n", pData->pMessage );
        else
            VRHI_ERR( "[VULKAN] %s\n", pData->pMessage );
    }
    else
    {
        VRHI_LOG( "[VULKAN] %s\n", pData->pMessage );
    }
    return VK_FALSE;
}

RENDERDOC_API_1_7_0* g_vhRenderDoc = nullptr;
int g_vhRenderDocVersion = 0;

static pRENDERDOC_GetAPI vhGetRenderDocAPI()
{
#ifdef _WIN32
    HMODULE mod = GetModuleHandleA( "renderdoc.dll" );
    return mod ? ( pRENDERDOC_GetAPI ) GetProcAddress( mod, "RENDERDOC_GetAPI" ) : nullptr;
#elif defined( __linux__ )
    return ( pRENDERDOC_GetAPI ) dlsym( RTLD_DEFAULT, "RENDERDOC_GetAPI" );
#else
    return nullptr;
#endif
}

void vhEnableRenderDoc( pRENDERDOC_GetAPI getAPI )
{
    if ( !getAPI || g_vhRenderDoc ) return;

    void* table = nullptr;
    if ( getAPI( eRENDERDOC_API_Version_1_7_0, &table ) != 1 && getAPI( eRENDERDOC_API_Version_1_1_2, &table ) != 1 )
    {
        VRHI_LOG( "    Failed to initialise RenderDoc API.\n" );
        return;
    }

    auto* api = ( RENDERDOC_API_1_7_0* ) table;
    if ( !api || !api->GetAPIVersion ) return;

    int major, minor, patch;
    api->GetAPIVersion( &major, &minor, &patch );
    VRHI_LOG( "    RenderDoc API %d.%d.%d\n", major, minor, patch );
    const int version = major * 10000 + minor * 100 + patch;
    if ( version < eRENDERDOC_API_Version_1_1_2 ) return;
    g_vhRenderDocVersion = version;
    g_vhRenderDoc = api;
}

// -------------------------------------------------------- RHI Device --------------------------------------------------------

static vkb::PhysicalDevice vhSelectPhysicalDevice_1_3( vkb::Instance& vkbInst, VkSurfaceKHR surface, bool headless, bool robust, bool withRT, int deviceIndex, vkb::PreferredDeviceType deviceType )
{
    vkb::PhysicalDeviceSelector selector( vkbInst );
    selector.require_present( !headless );
    if ( surface ) selector.set_surface( surface );

    VkPhysicalDeviceVulkan12Features v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    v12.timelineSemaphore = VK_TRUE;
    v12.descriptorIndexing = VK_TRUE;
    v12.runtimeDescriptorArray = VK_TRUE;
    v12.descriptorBindingPartiallyBound = VK_TRUE;
    v12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    v12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
    if ( withRT )
    {
        v12.bufferDeviceAddress = VK_TRUE;
    }

    VkPhysicalDeviceVulkan13Features v13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    v13.dynamicRendering = VK_TRUE;
    v13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceFeatures feat = { .robustBufferAccess = robust ? VK_TRUE : VK_FALSE };
    feat.independentBlend = VK_TRUE;
    feat.fillModeNonSolid = VK_TRUE;
    feat.samplerAnisotropy = VK_TRUE;
    feat.depthClamp = VK_TRUE;
    if ( withRT )
    {
        feat.shaderStorageImageWriteWithoutFormat = VK_TRUE;
        feat.shaderStorageImageReadWithoutFormat = VK_TRUE;
    }

    selector.set_minimum_version( 1, 3 ).set_required_features_12( v12 ).set_required_features_13( v13 ).set_required_features( feat );

    if ( deviceIndex >= 0 )
    {
        auto ret = selector.select_devices();
        if ( !ret || deviceIndex >= ( int ) ret.value().size() ) return {};
        return ret.value()[deviceIndex];
    }
    selector.prefer_gpu_device_type( deviceType ).allow_any_gpu_device_type( false );
    auto ret = selector.select();
    return ret ? ret.value() : vkb::PhysicalDevice{};
}

static vkb::PhysicalDevice vhSelectPhysicalDevice_1_2( vkb::Instance& vkbInst, VkSurfaceKHR surface, bool headless, bool robust, int deviceIndex, vkb::PreferredDeviceType deviceType )
{
    vkb::PhysicalDeviceSelector selector( vkbInst );
    selector.require_present( !headless );
    if ( surface ) selector.set_surface( surface );

    VkPhysicalDeviceVulkan12Features v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    v12.timelineSemaphore = VK_TRUE;
    v12.descriptorIndexing = VK_TRUE;
    v12.runtimeDescriptorArray = VK_TRUE;
    v12.descriptorBindingPartiallyBound = VK_TRUE;
    v12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    v12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;

    VkPhysicalDeviceDynamicRenderingFeaturesKHR dynRender = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
    dynRender.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceSynchronization2FeaturesKHR sync2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR };
    sync2.synchronization2 = VK_TRUE;

    VkPhysicalDeviceFeatures feat = { .robustBufferAccess = robust ? VK_TRUE : VK_FALSE };
    feat.independentBlend = VK_TRUE;
    feat.fillModeNonSolid = VK_TRUE;
    feat.samplerAnisotropy = VK_TRUE;
    feat.depthClamp = VK_TRUE;

    selector.set_minimum_version( 1, 2 )
        .add_required_extension( VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME ).add_required_extension( VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME )
        .add_required_extension_features( dynRender ).add_required_extension_features( sync2 )
        .set_required_features_12( v12 ).set_required_features( feat );

    if ( deviceIndex >= 0 )
    {
        auto ret = selector.select_devices();
        if ( !ret || deviceIndex >= ( int ) ret.value().size() ) return {};
        return ret.value()[deviceIndex];
    }
    selector.prefer_gpu_device_type( deviceType ).allow_any_gpu_device_type( false );
    auto ret = selector.select();
    return ret ? ret.value() : vkb::PhysicalDevice{};
}

void vhInit( bool quiet )
{
    if ( !quiet ) VRHI_LOG( "Initialising %s RHI ...\n", g_vhInit.useMetal && !g_vhInit.nullMode ? "Metal" : "Vulkan" );
    g_vhErrorCounter = 0;
    g_vhPSOCompileCounter = 0;
    g_vhFrameCount = 0;
    g_vhFramesInFlight = 2;

    VkSurfaceKHR primarySurface = VK_NULL_HANDLE;

    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    if ( g_vhDevice )
    {
        if ( !quiet ) VRHI_LOG( "vhInit() : RHI already initialised!\n" );
        return;
    }

    g_vhCmdArena.Init();

    // Temporarily disable debugBlockWaitForBackend to avoid deadlock during initialisation
    bool originalDebugBlockWaitForBackend = g_vhInit.debugBlockWaitForBackend;
    g_vhInit.debugBlockWaitForBackend = false;

    bool requestDebugUtils = g_vhInit.renderdoc;
    g_vhNullMode = g_vhInit.nullMode;
    if ( g_vhNullMode )
    {
        // Force headless - there is no surface or swapchain in null mode
        g_vhInit.headless = true;

        // Create null device as the NVRHI backend
        g_vhDevice = nvrhi::DeviceHandle::Create( new vhNullDevice() );
        g_vhVulkanDevice = nullptr;

        // Populate device info for null mode
        g_vhDeviceInfo = {};
        g_vhDeviceInfo.name = "NULL Device";
        g_vhDeviceInfo.driver = "None";
        g_vhDeviceInfo.apiVersion = "N/A";
        g_vhDeviceInfo.summary = "NULL RHI Mode - No GPU";

        // Skip straight to frame state, dummy resources, and backend thread
        goto vrhi_init_post_device;
    }

    if ( g_vhInit.useMetal )
    {
#if defined(__APPLE__)
        if ( !quiet ) VRHI_LOG( "    Creating Metal device...\n" );

        nvrhi::metal::DeviceDesc deviceDesc;
        deviceDesc.errorCB = &g_vhVKMessageCallback;
        nvrhi::metal::DeviceHandle device = nvrhi::metal::createDevice( deviceDesc );
        if ( !device || !device->getNativeDevice().pointer || !device->getNativeCommandQueue().pointer )
        {
            VRHI_ERR( "vhInit(): Failed to create the Metal device.\n" );
            exit( 1 );
        }
        g_vhMetalDevice = device.Get();
        g_vhDevice = device;

        if ( g_vhInit.debug )
        {
            if ( !quiet ) VRHI_LOG( "    Wrapping nvrhi device with validation layer...\n" );
            g_vhDevice = nvrhi::validation::createValidationLayer( g_vhDevice );
        }

        g_vhDeviceInfo = {};
        g_vhDeviceInfo.name = "Metal Device";
        g_vhDeviceInfo.driver = "Metal";
        g_vhDeviceInfo.apiVersion = "Metal";
        g_vhDeviceInfo.queues = "Graphics";
        g_vhDeviceInfo.summary = "Native Metal backend";

        // The backend targets MSL 3.0 and Metal 3 supports its 16-bit arithmetic types.
        const bool shader16 = vhMetalSupportsShader16( g_vhMetalDevice->getNativeDevice().pointer );
        g_vhDeviceInfo.shaderFloat16 = g_vhInit.shaderFloat16 && shader16;
        g_vhDeviceInfo.shaderInt16 = g_vhInit.shaderInt16 && shader16;

        // Conservative limits also cover devices using classic Metal bindings.
        g_vhDeviceInfo.bindless                     = true;
        g_vhDeviceInfo.maxBindlessSampledImages     = vhMetalHasArgumentBufferTier2( g_vhMetalDevice->getNativeDevice().pointer ) ? 1000000 : 96;
        g_vhDeviceInfo.maxBindlessStorageImages     = 96;
        g_vhDeviceInfo.maxBindlessStorageBuffers    = 31;
        g_vhDeviceInfo.maxBindlessUniformBuffers    = 31;
        g_vhDeviceInfo.maxBindlessSamplers          = 16;
        g_vhDeviceInfo.maxBoundDescriptorSets       = 1;
        g_vhDeviceInfo.maxPerStageResources         = 128;
        // Metal bindings snapshot descriptors during recording.
        // Update-after-bind is not supported; its mask and limits remain zero.

        g_vhDeviceInfo.maxTextureSize      = 16384;
        g_vhDeviceInfo.maxColorAttachments = 8;
        g_vhDeviceInfo.drawIndirectCount   = true;
        g_vhDeviceInfo.totalVRAM           = g_vhMetalDevice->getNativeDeviceMemorySize();

        goto vrhi_init_post_device;
#else
        VRHI_ERR( "vhInit(): The Metal backend is macOS only.\n" );
        exit( 1 );
#endif
    }

    // Create VkInstance (via vk-bootstrap)
    {
        auto getAPI = g_vhInit.renderdoc ? vhGetRenderDocAPI() : nullptr;
        vhEnableRenderDoc( getAPI );
#ifdef __linux__
        // The injected RenderDoc layer already requests VK_EXT_debug_utils, so a second request is a duplicate.
        if ( getAPI ) requestDebugUtils = false;
#endif

        if ( !quiet ) VRHI_LOG( "    Creating VK Instance (via vk-bootstrap)\n" );
        vkb::InstanceBuilder instBuilder;
        instBuilder.set_app_name( g_vhInit.appName.c_str() )
            .set_engine_name( g_vhInit.engineName.c_str() )
            .require_api_version( 1, 3, 0 )
            .set_headless( g_vhInit.headless )
            .request_validation_layers( g_vhInit.debug )
            .set_debug_callback( vhVKDebugCallback );
        if ( requestDebugUtils ) instBuilder.enable_extension( VK_EXT_DEBUG_UTILS_EXTENSION_NAME );

        instBuilder.enable_extension( VK_KHR_SURFACE_EXTENSION_NAME );
        if ( !g_vhInit.headless )
        {
            auto sysInfo = vkb::SystemInfo::get_system_info();
            if ( sysInfo && sysInfo.value().is_extension_available( VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME ) )
                instBuilder.enable_extension( VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME );
        }
#ifdef __APPLE__
        if ( !g_vhInit.headless )
            instBuilder.enable_extension( VK_EXT_METAL_SURFACE_EXTENSION_NAME );
        instBuilder.enable_extension( VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME );
#endif

        auto instRet = instBuilder.build();
        if ( !instRet )
        {
            VRHI_LOG( "Failed to create Vulkan Instance: %s\n", instRet.error().message().c_str() );
            exit( 1 );
        }

        vkb::Instance vkbInst = instRet.value();
        g_vulkanInstance = vkbInst.instance;
        g_vulkanDebugMessenger = vkbInst.debug_messenger;

#ifdef _WIN32
        // The layer loads renderdoc.dll while the instance is created, so look again if it was absent.
        if ( g_vhInit.renderdoc && !getAPI ) vhEnableRenderDoc( vhGetRenderDocAPI() );
#endif

        // Initialise vulkan.hpp dynamic dispatcher with instance functions
        if ( !quiet ) VRHI_LOG( "    Initialising vulkan.hpp dynamic dispatcher with instance functions\n" );
        VULKAN_HPP_DEFAULT_DISPATCHER.init( g_vulkanInstance, vkGetInstanceProcAddr );

        // Surface Creation
        primarySurface = vhCreateSurface( g_vulkanInstance, g_vhInit.windowHandle, g_vhInit.displayHandle,
            g_vhInit.headless, g_vhInit.linuxUseWayland, g_vhInit.macOSWindowIsNSView, quiet );

        // Physical Device Selection (via vk-bootstrap)

        if ( !quiet ) VRHI_LOG( "    Selecting physical device (via vk-bootstrap)\n" );

        vkb::PhysicalDevice vkbPhys;
        bool selectedRT = false;
        bool using12Fallback = false;

        const bool autoPick = g_vhInit.deviceIndex < 0;
        for ( auto deviceType : { vkb::PreferredDeviceType::discrete, vkb::PreferredDeviceType::integrated, vkb::PreferredDeviceType::virtual_gpu, vkb::PreferredDeviceType::other, vkb::PreferredDeviceType::cpu } )
        {
            if ( !g_vhInit.forceVulkan12 )
            {
                vkbPhys = vhSelectPhysicalDevice_1_3( vkbInst, primarySurface, g_vhInit.headless, g_vhInit.robust, g_vhInit.raytracing, g_vhInit.deviceIndex, deviceType );
                if ( vkbPhys.physical_device )
                {
                    selectedRT = g_vhInit.raytracing;
                }
                else if ( g_vhInit.raytracing && autoPick )
                {
                    if ( !quiet ) VRHI_LOG( "    No RT-capable Vulkan 1.3 device found, retrying without RT.\n" );
                    vkbPhys = vhSelectPhysicalDevice_1_3( vkbInst, primarySurface, g_vhInit.headless, g_vhInit.robust, false, g_vhInit.deviceIndex, deviceType );
                }
            }

            if ( !vkbPhys.physical_device )
            {
                if ( !quiet ) VRHI_LOG( "    %s, trying Vulkan 1.2 + KHR_dynamic_rendering + KHR_synchronization2.\n",
                    g_vhInit.forceVulkan12 ? "forceVulkan12 set" : "No Vulkan 1.3 device found" );
                vkbPhys = vhSelectPhysicalDevice_1_2( vkbInst, primarySurface, g_vhInit.headless, g_vhInit.robust, g_vhInit.deviceIndex, deviceType );
                if ( vkbPhys.physical_device ) using12Fallback = true;
            }
            if ( vkbPhys.physical_device || !autoPick ) break;
        }

        if ( !vkbPhys.physical_device )
        {
            VRHI_LOG( "Failed to select suitable physical device.\n" );
            exit( 1 );
        }

        g_vulkanPhysicalDevice = vkbPhys.physical_device;
        if ( !quiet ) VRHI_LOG( "    Selected GPU Device: %s\n", vkbPhys.name.c_str() );

        VkPhysicalDeviceSubgroupProperties subgroupProps = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
        VkPhysicalDeviceVulkan12Properties v12Props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
        v12Props.pNext = &subgroupProps;
        VkPhysicalDeviceDriverProperties driverProps = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        driverProps.pNext = &v12Props;
        VkPhysicalDeviceProperties2 props2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        props2.pNext = &driverProps;
        VkPhysicalDeviceVulkan12Features supportedV12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
#if defined(VK_ENABLE_BETA_EXTENSIONS)
        // Portability drivers (MoltenVK) gate non-zero sampler mip bias behind this feature.
        bool portabilitySubset = vkbPhys.is_extension_present( VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME );
        VkPhysicalDevicePortabilitySubsetFeaturesKHR supportedPortability = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR };
        if ( portabilitySubset ) supportedV12.pNext = &supportedPortability;
#endif
        VkPhysicalDeviceFeatures2 features2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        features2.pNext = &supportedV12;
        vkGetPhysicalDeviceProperties2( g_vulkanPhysicalDevice, &props2 );
        vkGetPhysicalDeviceFeatures2( g_vulkanPhysicalDevice, &features2 );
        VRHI_LOG( "    Vulkan Driver: %s (%s)\n", driverProps.driverName, driverProps.driverInfo );

        // Populate device info struct
        const char* deviceTypeStr = "Unknown";
        switch ( props2.properties.deviceType )
        {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   deviceTypeStr = "Discrete GPU"; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: deviceTypeStr = "Integrated GPU"; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:     deviceTypeStr = "Virtual GPU"; break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU:             deviceTypeStr = "CPU"; break;
            default:                                      deviceTypeStr = "Other"; break;
        }

        g_vhDeviceInfo.name = std::string( props2.properties.deviceName ) + " - " + deviceTypeStr;
        g_vhDeviceInfo.driver = std::string( driverProps.driverName ) + " " + std::string( driverProps.driverInfo );
        g_vhDeviceInfo.apiVersion = std::to_string( VK_API_VERSION_MAJOR( props2.properties.apiVersion ) ) + "." +
            std::to_string( VK_API_VERSION_MINOR( props2.properties.apiVersion ) ) + "." +
            std::to_string( VK_API_VERSION_PATCH( props2.properties.apiVersion ) );
        vhGetSubgroupSupport( subgroupProps, g_vhDeviceInfo.subgroupStages, g_vhDeviceInfo.subgroupOperations );
        g_vhDeviceInfo.maxTextureSize = props2.properties.limits.maxImageDimension2D;
        g_vhDeviceInfo.maxColorAttachments = props2.properties.limits.maxColorAttachments;
        g_vhDeviceInfo.maxBindlessSampledImages  = std::min( props2.properties.limits.maxPerStageDescriptorSampledImages,  props2.properties.limits.maxDescriptorSetSampledImages );
        g_vhDeviceInfo.maxBindlessStorageImages  = std::min( props2.properties.limits.maxPerStageDescriptorStorageImages,  props2.properties.limits.maxDescriptorSetStorageImages );
        g_vhDeviceInfo.maxBindlessStorageBuffers = std::min( props2.properties.limits.maxPerStageDescriptorStorageBuffers, props2.properties.limits.maxDescriptorSetStorageBuffers );
        g_vhDeviceInfo.maxBindlessUniformBuffers = std::min( props2.properties.limits.maxPerStageDescriptorUniformBuffers, props2.properties.limits.maxDescriptorSetUniformBuffers );
        g_vhDeviceInfo.maxBindlessSamplers       = std::min( props2.properties.limits.maxPerStageDescriptorSamplers,       props2.properties.limits.maxDescriptorSetSamplers );
        g_vhDeviceInfo.maxBoundDescriptorSets    = props2.properties.limits.maxBoundDescriptorSets;
        g_vhDeviceInfo.maxPerStageResources      = props2.properties.limits.maxPerStageResources;

        if ( supportedV12.descriptorBindingSampledImageUpdateAfterBind ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_SAMPLED_IMAGE;
        if ( supportedV12.descriptorBindingStorageImageUpdateAfterBind ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_STORAGE_IMAGE;
        if ( supportedV12.descriptorBindingStorageBufferUpdateAfterBind ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_STORAGE_BUFFER;
        if ( supportedV12.descriptorBindingUniformBufferUpdateAfterBind ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_UNIFORM_BUFFER;
        if ( supportedV12.descriptorBindingUniformTexelBufferUpdateAfterBind ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_UNIFORM_TEXEL_BUFFER;
        if ( supportedV12.descriptorBindingStorageTexelBufferUpdateAfterBind ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_STORAGE_TEXEL_BUFFER;
        if ( supportedV12.descriptorBindingUpdateUnusedWhilePending ) g_vhDeviceInfo.bindlessUpdateAfterBind |= VRHI_UAB_UPDATE_UNUSED_WHILE_PENDING;

        g_vhDeviceInfo.maxBindlessSampledImagesUAB  = std::min( v12Props.maxPerStageDescriptorUpdateAfterBindSampledImages,  v12Props.maxDescriptorSetUpdateAfterBindSampledImages );
        g_vhDeviceInfo.maxBindlessStorageImagesUAB  = std::min( v12Props.maxPerStageDescriptorUpdateAfterBindStorageImages,  v12Props.maxDescriptorSetUpdateAfterBindStorageImages );
        g_vhDeviceInfo.maxBindlessStorageBuffersUAB = std::min( v12Props.maxPerStageDescriptorUpdateAfterBindStorageBuffers, v12Props.maxDescriptorSetUpdateAfterBindStorageBuffers );
        g_vhDeviceInfo.maxBindlessUniformBuffersUAB = std::min( v12Props.maxPerStageDescriptorUpdateAfterBindUniformBuffers, v12Props.maxDescriptorSetUpdateAfterBindUniformBuffers );
        g_vhDeviceInfo.maxBindlessSamplersUAB       = std::min( v12Props.maxPerStageDescriptorUpdateAfterBindSamplers,       v12Props.maxDescriptorSetUpdateAfterBindSamplers );

        // Get memory heap info
        VkPhysicalDeviceMemoryProperties memProps;
        vkGetPhysicalDeviceMemoryProperties( g_vulkanPhysicalDevice, &memProps );
        for ( uint32_t i = 0; i < memProps.memoryHeapCount; ++i )
        {
            if ( memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT )
            {
                g_vhDeviceInfo.totalVRAM += memProps.memoryHeaps[i].size;
            }
        }

        // Device Creation & Queues (via vk-bootstrap)

        bool rtExtEnabled = false;
        bool rayQueryEnabled = false;
        bool nvLssEnabled = false;
        bool maintenance5Enabled = false;
        bool pipelineLibraryEnabled = false;
        if ( g_vhInit.raytracing && selectedRT )
        {
            rtExtEnabled = vkbPhys.enable_extension_if_present( VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME ) &&
                vkbPhys.enable_extension_if_present( VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME ) &&
                vkbPhys.enable_extension_if_present( VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME );
            if ( rtExtEnabled )
            {
                rayQueryEnabled = vkbPhys.enable_extension_if_present( VK_KHR_RAY_QUERY_EXTENSION_NAME );
                nvLssEnabled = vkbPhys.enable_extension_if_present( VK_NV_RAY_TRACING_LINEAR_SWEPT_SPHERES_EXTENSION_NAME );
                maintenance5Enabled = vkbPhys.enable_extension_if_present( VK_KHR_MAINTENANCE_5_EXTENSION_NAME );
                pipelineLibraryEnabled = vkbPhys.enable_extension_if_present( VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME );
            }
        }

        bool robustness2Enabled = false;
        if ( g_vhInit.robust )
        {
            robustness2Enabled = vkbPhys.enable_extension_if_present( VK_EXT_ROBUSTNESS_2_EXTENSION_NAME );
        }
        bool fragmentShadingRateEnabled = false;
        if ( g_vhInit.fragmentShadingRate )
            fragmentShadingRateEnabled = vkbPhys.enable_extension_if_present( VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME );

        bool presentWaitEnabled = false;
        if ( g_vhInit.presentWait )
        {
            bool haveId   = vkbPhys.enable_extension_if_present( VK_KHR_PRESENT_ID_EXTENSION_NAME );
            bool haveWait = vkbPhys.enable_extension_if_present( VK_KHR_PRESENT_WAIT_EXTENSION_NAME );
            presentWaitEnabled = haveId && haveWait;
        }

        bool shaderDrawParametersEnabled = vkbPhys.enable_extension_if_present( "VK_KHR_shader_draw_parameters" );
        if ( shaderDrawParametersEnabled && !quiet ) VRHI_LOG( "    Enabled VK_KHR_shader_draw_parameters extension.\n" );

        bool memoryBudgetEnabled = vkbPhys.enable_extension_if_present( VK_EXT_MEMORY_BUDGET_EXTENSION_NAME );
        if ( memoryBudgetEnabled && !quiet ) VRHI_LOG( "    Enabled VK_EXT_memory_budget extension.\n" );
        g_vhMemoryBudgetEnabled = memoryBudgetEnabled;

        // Enable whichever update-after-bind bits the device supports (free permissions; opt-in per table).
        VkPhysicalDeviceVulkan12Features uabFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        uabFeatures.descriptorBindingSampledImageUpdateAfterBind = supportedV12.descriptorBindingSampledImageUpdateAfterBind;
        uabFeatures.descriptorBindingStorageImageUpdateAfterBind = supportedV12.descriptorBindingStorageImageUpdateAfterBind;
        uabFeatures.descriptorBindingStorageBufferUpdateAfterBind = supportedV12.descriptorBindingStorageBufferUpdateAfterBind;
        uabFeatures.descriptorBindingUniformBufferUpdateAfterBind = supportedV12.descriptorBindingUniformBufferUpdateAfterBind;
        uabFeatures.descriptorBindingUniformTexelBufferUpdateAfterBind = supportedV12.descriptorBindingUniformTexelBufferUpdateAfterBind;
        uabFeatures.descriptorBindingStorageTexelBufferUpdateAfterBind = supportedV12.descriptorBindingStorageTexelBufferUpdateAfterBind;
        uabFeatures.descriptorBindingUpdateUnusedWhilePending = supportedV12.descriptorBindingUpdateUnusedWhilePending;
        vkbPhys.enable_extension_features_if_present( uabFeatures );

        VkPhysicalDeviceVulkan12Features drawIndirectCountFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        drawIndirectCountFeatures.drawIndirectCount = VK_TRUE;
        g_vhDeviceInfo.drawIndirectCount = vkbPhys.enable_extension_features_if_present( drawIndirectCountFeatures );

        VkPhysicalDeviceVulkan12Features samplerFilterMinmaxFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        samplerFilterMinmaxFeatures.samplerFilterMinmax = VK_TRUE;
        g_vhDeviceInfo.samplerFilterMinmax = vkbPhys.enable_extension_features_if_present( samplerFilterMinmaxFeatures );

        g_vhDeviceInfo.shaderFloat16 = false;
        if ( g_vhInit.shaderFloat16 )
        {
            VkPhysicalDeviceVulkan12Features f16 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
            f16.shaderFloat16 = VK_TRUE;
            g_vhDeviceInfo.shaderFloat16 = vkbPhys.enable_extension_features_if_present( f16 );
            if ( !quiet ) VRHI_LOG( g_vhDeviceInfo.shaderFloat16 ? "    Enabled shaderFloat16.\n" : "    shaderFloat16 requested but unsupported; continuing.\n" );
        }
        g_vhDeviceInfo.shaderInt16 = false;
        if ( g_vhInit.shaderInt16 )
        {
            VkPhysicalDeviceFeatures i16 = {};
            i16.shaderInt16 = VK_TRUE;
            g_vhDeviceInfo.shaderInt16 = vkbPhys.enable_features_if_present( i16 );
            if ( !quiet ) VRHI_LOG( g_vhDeviceInfo.shaderInt16 ? "    Enabled shaderInt16.\n" : "    shaderInt16 requested but unsupported; continuing.\n" );
        }

        VkPhysicalDeviceFeatures pipelineStats = {};
        pipelineStats.pipelineStatisticsQuery = VK_TRUE;
        g_vhDeviceInfo.pipelineStatistics = vkbPhys.enable_features_if_present( pipelineStats );

        if ( !g_vhInit.extraDeviceExtensions.empty() )
        {
            std::vector< std::string > alreadyEnabled = vkbPhys.get_extensions();
            for ( const std::string& ext : g_vhInit.extraDeviceExtensions )
            {
                if ( std::find( alreadyEnabled.begin(), alreadyEnabled.end(), ext ) != alreadyEnabled.end() )
                    continue;
                bool ok = vkbPhys.enable_extension_if_present( ext.c_str() );
                if ( ok ) alreadyEnabled.push_back( ext );
                if ( !quiet ) VRHI_LOG( ok ? "    Enabled extra extension: %s\n" : "    Extra extension unavailable, skipping: %s\n", ext.c_str() );
            }
        }

        if ( !quiet ) VRHI_LOG( "    Creating VK Logical Device (via vk-bootstrap)%s\n", using12Fallback ? " [Vulkan 1.2 + KHR extensions]" : "" );
        vkb::DeviceBuilder devBuilder( vkbPhys );

        VkPhysicalDeviceAccelerationStructureFeaturesKHR accelFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
        VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtPipelineFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR };
        VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        VkPhysicalDeviceRayTracingLinearSweptSpheresFeaturesNV lssFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_LINEAR_SWEPT_SPHERES_FEATURES_NV };

        if ( rtExtEnabled )
        {
            accelFeatures.accelerationStructure = VK_TRUE;
            rtPipelineFeatures.rayTracingPipeline = VK_TRUE;
            devBuilder.add_pNext( &accelFeatures );
            devBuilder.add_pNext( &rtPipelineFeatures );
            if ( rayQueryEnabled )
            {
                rayQueryFeatures.rayQuery = VK_TRUE;
                devBuilder.add_pNext( &rayQueryFeatures );
            }
            if ( nvLssEnabled )
            {
                lssFeatures.spheres = VK_TRUE;
                lssFeatures.linearSweptSpheres = VK_TRUE;
                devBuilder.add_pNext( &lssFeatures );
            }
            if ( !quiet ) VRHI_LOG( "    Ray Tracing extensions enabled.%s%s%s%s\n", rayQueryEnabled ? " (Ray Query)" : "", nvLssEnabled ? " (LSS)" : "", maintenance5Enabled ? " (Maint5)" : "", pipelineLibraryEnabled ? " (PipelineLib)" : "" );
        }
        else
        {
            if ( !quiet ) VRHI_LOG( "    Ray Tracing extensions missing. RT features disabled.\n" );
        }

        VkPhysicalDeviceRobustness2FeaturesEXT robustness2Features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
        VkPhysicalDeviceFragmentShadingRateFeaturesKHR fragmentShadingRateFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
        if ( robustness2Enabled )
        {
            // Query supported features first!
            VkPhysicalDeviceRobustness2FeaturesEXT supported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
            VkPhysicalDeviceFeatures2 features2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features2.pNext = &supported;
            vkGetPhysicalDeviceFeatures2( vkbPhys.physical_device, &features2 );

            if ( supported.nullDescriptor ) robustness2Features.nullDescriptor = VK_TRUE;
            if ( supported.robustBufferAccess2 ) robustness2Features.robustBufferAccess2 = VK_TRUE;
            if ( supported.robustImageAccess2 ) robustness2Features.robustImageAccess2 = VK_TRUE;

            devBuilder.add_pNext( &robustness2Features );
            if ( !quiet ) VRHI_LOG( "    Robustness2 extension enabled.\n" );
        }
        else
        {
            if ( !quiet && g_vhInit.robust ) VRHI_LOG( "    Robustness2 extension missing or disabled.\n" );
        }

        if ( fragmentShadingRateEnabled )
        {
            VkPhysicalDeviceFragmentShadingRateFeaturesKHR supported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
            VkPhysicalDeviceFeatures2 features2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features2.pNext = &supported;
            vkGetPhysicalDeviceFeatures2( vkbPhys.physical_device, &features2 );

            if ( supported.pipelineFragmentShadingRate )   fragmentShadingRateFeatures.pipelineFragmentShadingRate   = VK_TRUE;
            if ( supported.attachmentFragmentShadingRate ) fragmentShadingRateFeatures.attachmentFragmentShadingRate = VK_TRUE;

            devBuilder.add_pNext( &fragmentShadingRateFeatures );
            if ( !quiet ) VRHI_LOG( "    Fragment shading rate (VRS) extension enabled.\n" );
        }

        VkPhysicalDevicePresentIdFeaturesKHR   presentIdFeatures   = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
        VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
        if ( presentWaitEnabled )
        {
            VkPhysicalDevicePresentIdFeaturesKHR   supId   = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
            VkPhysicalDevicePresentWaitFeaturesKHR supWait = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
            supId.pNext = &supWait;
            VkPhysicalDeviceFeatures2 features2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features2.pNext = &supId;
            vkGetPhysicalDeviceFeatures2( vkbPhys.physical_device, &features2 );

            if ( supId.presentId && supWait.presentWait )
            {
                presentIdFeatures.presentId     = VK_TRUE;
                presentWaitFeatures.presentWait = VK_TRUE;
                // Two separate add_pNext calls: vkb's setup_pNext_chain overwrites every struct's
                // pNext field from its vector ordering; the struct's own pNext is not consulted.
                devBuilder.add_pNext( &presentIdFeatures );
                devBuilder.add_pNext( &presentWaitFeatures );
                if ( !quiet ) VRHI_LOG( "    Present wait (VK_KHR_present_id/present_wait) enabled.\n" );
            }
            else
            {
                presentWaitEnabled = false;
            }
        }

        VkPhysicalDeviceVulkan11Features v11Feat = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        if ( shaderDrawParametersEnabled )
        {
            v11Feat.shaderDrawParameters = VK_TRUE;
            devBuilder.add_pNext( &v11Feat );
        }

#if defined(VK_ENABLE_BETA_EXTENSIONS)
        VkPhysicalDevicePortabilitySubsetFeaturesKHR portabilityFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR };
        const bool enablePortabilityFeatures = supportedPortability.samplerMipLodBias || supportedPortability.multisampleArrayImage;
        if ( portabilitySubset && enablePortabilityFeatures )
        {
            portabilityFeatures.samplerMipLodBias = supportedPortability.samplerMipLodBias;
            portabilityFeatures.multisampleArrayImage = supportedPortability.multisampleArrayImage;
            devBuilder.add_pNext( &portabilityFeatures );
        }
#endif

        auto devRet = devBuilder.build();
        if ( !devRet )
        {
            VRHI_LOG( "Failed to create Vulkan Device: %s\n", devRet.error().message().c_str() );
            exit( 1 );
        }

        g_vulkanBDevice = std::make_unique<vkb::Device>( devRet.value() );
        g_vulkanDevice = g_vulkanBDevice->device;

        // Verify RT enablement via function pointers
        if ( rtExtEnabled )
        {
            auto fp = vkGetDeviceProcAddr( g_vulkanDevice, "vkCreateAccelerationStructureKHR" );
            if ( !fp )
            {
                rtExtEnabled = false;
                if ( !quiet ) VRHI_LOG( "    WARNING: RT extensions requested but vkCreateAccelerationStructureKHR not found. Disabling RT.\n" );
            }
        }
        g_vhRayTracingEnabled = rtExtEnabled;
        g_vhPresentWaitEnabled = presentWaitEnabled;

        // Get Queues
        auto graphicsQueueRet = g_vulkanBDevice->get_queue( vkb::QueueType::graphics );
        if ( !graphicsQueueRet )
        {
            VRHI_LOG( "Failed to get graphics queue: %s\n", graphicsQueueRet.error().message().c_str() );
            exit( 1 );
        }
        g_vulkanGraphicsQueue = graphicsQueueRet.value();
        g_QueueFamilyGraphics = g_vulkanBDevice->get_queue_index( vkb::QueueType::graphics ).value();

        auto computeQueueRet = g_vulkanBDevice->get_queue( vkb::QueueType::compute );
        if ( computeQueueRet )
        {
            g_vulkanComputeQueue = computeQueueRet.value();
            g_QueueFamilyCompute = g_vulkanBDevice->get_queue_index( vkb::QueueType::compute ).value();
        }
        else
        {
            g_vulkanComputeQueue = g_vulkanGraphicsQueue;
            g_QueueFamilyCompute = g_QueueFamilyGraphics;
        }

        auto transferQueueRet = g_vulkanBDevice->get_queue( vkb::QueueType::transfer );
        if ( transferQueueRet )
        {
            g_vulkanTransferQueue = transferQueueRet.value();
            g_QueueFamilyTransfer = g_vulkanBDevice->get_queue_index( vkb::QueueType::transfer ).value();
        }
        else
        {
            g_vulkanTransferQueue = g_vulkanComputeQueue;
            g_QueueFamilyTransfer = g_QueueFamilyCompute;
        }

        static std::vector<std::string> s_enabledExtensions;
        s_enabledExtensions.clear();
        if ( using12Fallback )
        {
            s_enabledExtensions.push_back( VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME );
            s_enabledExtensions.push_back( VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME );
        }
        if ( g_vhRayTracingEnabled )
        {
            s_enabledExtensions.push_back( VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME );
            s_enabledExtensions.push_back( VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME );
            s_enabledExtensions.push_back( VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME );
            if ( rayQueryEnabled )
            {
                s_enabledExtensions.push_back( VK_KHR_RAY_QUERY_EXTENSION_NAME );
            }
            if ( nvLssEnabled )
            {
                s_enabledExtensions.push_back( VK_NV_RAY_TRACING_LINEAR_SWEPT_SPHERES_EXTENSION_NAME );
            }
            if ( maintenance5Enabled )
            {
                s_enabledExtensions.push_back( VK_KHR_MAINTENANCE_5_EXTENSION_NAME );
            }
            if ( pipelineLibraryEnabled )
            {
                s_enabledExtensions.push_back( VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME );
            }
        }
        if ( robustness2Enabled )
        {
            s_enabledExtensions.push_back( VK_EXT_ROBUSTNESS_2_EXTENSION_NAME );
        }
        if ( fragmentShadingRateEnabled )
        {
            s_enabledExtensions.push_back( VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME );
        }
        if ( presentWaitEnabled )
        {
            s_enabledExtensions.push_back( VK_KHR_PRESENT_ID_EXTENSION_NAME );
            s_enabledExtensions.push_back( VK_KHR_PRESENT_WAIT_EXTENSION_NAME );
        }
        if ( shaderDrawParametersEnabled )
        {
            s_enabledExtensions.push_back( VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME );
        }
        if ( memoryBudgetEnabled )
        {
            s_enabledExtensions.push_back( VK_EXT_MEMORY_BUDGET_EXTENSION_NAME );
        }

        g_vulkanEnabledExtensionCount = ( uint32_t ) s_enabledExtensions.size();

        static std::vector<const char*> s_enabledExtensionPointers;
        s_enabledExtensionPointers.clear();
        for ( const auto& ext : s_enabledExtensions ) s_enabledExtensionPointers.push_back( ext.c_str() );

        if ( !quiet ) VRHI_LOG( "    Selected VK Queues: Graphics %d, Compute %d, Transfer %d\n", g_QueueFamilyGraphics, g_QueueFamilyCompute, g_QueueFamilyTransfer );

        // Populate queues string for device info
        char queuesBuffer[256];
        snprintf( queuesBuffer, sizeof( queuesBuffer ), "Graphics:%d Compute:%d Transfer:%d", g_QueueFamilyGraphics, g_QueueFamilyCompute, g_QueueFamilyTransfer );
        g_vhDeviceInfo.queues = std::string( queuesBuffer );

        // Store features we know from extension checking
        g_vhDeviceInfo.raytracing = g_vhRayTracingEnabled;
        g_vhDeviceInfo.memoryBudget = memoryBudgetEnabled;
        g_vhDeviceInfo.presentWait = g_vhPresentWaitEnabled;

        if ( !quiet ) VRHI_LOG( "    Created VK Logical Device.\n" );

        // NVRHI Handover

        if ( !quiet ) VRHI_LOG( "    Linking to nvRHI .... \n" );

        // Required by NVRHI Vulkan backend - initialises vk::DispatchLoaderDynamic for function pointers.
        VULKAN_HPP_DEFAULT_DISPATCHER.init( g_vulkanInstance, vkGetInstanceProcAddr, g_vulkanDevice, vkGetDeviceProcAddr );

        nvrhi::vulkan::DeviceDesc nvrhiDesc;
        nvrhiDesc.errorCB = &g_vhVKMessageCallback;
        nvrhiDesc.instance = g_vulkanInstance;
        nvrhiDesc.physicalDevice = g_vulkanPhysicalDevice;
        nvrhiDesc.device = g_vulkanDevice;

        nvrhiDesc.graphicsQueue = g_vulkanGraphicsQueue;
        nvrhiDesc.graphicsQueueIndex = g_QueueFamilyGraphics;
        nvrhiDesc.computeQueue = g_vulkanComputeQueue;
        nvrhiDesc.computeQueueIndex = g_QueueFamilyCompute;
        nvrhiDesc.transferQueue = g_vulkanTransferQueue;
        nvrhiDesc.transferQueueIndex = g_QueueFamilyTransfer;

        std::vector<const char*> instanceExtensions;
        if ( g_vhInit.renderdoc ) instanceExtensions.push_back( VK_EXT_DEBUG_UTILS_EXTENSION_NAME );

        nvrhiDesc.deviceExtensions = s_enabledExtensionPointers.data();
        nvrhiDesc.numDeviceExtensions = ( uint32_t ) s_enabledExtensionPointers.size();
        nvrhiDesc.instanceExtensions = instanceExtensions.data();
        nvrhiDesc.numInstanceExtensions = ( uint32_t ) instanceExtensions.size();

        nvrhiDesc.bufferDeviceAddressSupported = g_vhRayTracingEnabled;

        if ( !g_vhInit.psoCacheInitialData.empty() )
        {
            vhPSOCacheKey zeroKey = {};
            bool keySet = memcmp( &g_vhInit.psoCacheValidateKey, &zeroKey, sizeof( zeroKey ) ) != 0;
            bool keyMismatch = false;
            if ( keySet )
            {
                vhPSOCacheKey actualKey = vhGetPSOCacheKey();
                keyMismatch = memcmp( &actualKey, &g_vhInit.psoCacheValidateKey, sizeof( actualKey ) ) != 0;
            }

            if ( keyMismatch )
            {
                if ( !quiet ) VRHI_LOG( "    PSO cache key mismatch; discarding seed blob.\n" );
            }
            else
            {
                nvrhiDesc.pipelineCacheInitialData = g_vhInit.psoCacheInitialData.data();
                nvrhiDesc.pipelineCacheInitialDataSize = g_vhInit.psoCacheInitialData.size();
            }
        }

        g_vhDevice = nvrhi::vulkan::createDevice( nvrhiDesc );
        if ( !g_vhDevice )
        {
            VRHI_LOG( "Failed to create NVRHI device!\n" );
            exit( 1 );
        }
        g_vhVulkanDevice = ( nvrhi::vulkan::IDevice* ) g_vhDevice.Get();

        if ( g_vhInit.debug )
        {
            // Wrap with validation layer in debug builds - catches state tracking errors
            if ( !quiet ) VRHI_LOG( "    Wrapping nvrhi device with validation layer...\n" );
            g_vhDevice = nvrhi::validation::createValidationLayer( g_vhDevice );
        }

        // Auto-detect remaining features
        g_vhDeviceInfo.bindless = supportedV12.descriptorIndexing && supportedV12.runtimeDescriptorArray;
        g_vhDeviceInfo.vrs = vhQueryFeatureSupport_Internal( nvrhi::Feature::VariableRateShading );
        g_vhDeviceInfo.asyncCompute = vhQueryFeatureSupport_Internal( nvrhi::Feature::CopyQueue );
#if defined(VK_ENABLE_BETA_EXTENSIONS)
        g_vhDeviceInfo.samplerMipLodBias = !portabilitySubset || supportedPortability.samplerMipLodBias == VK_TRUE;
#else
        g_vhDeviceInfo.samplerMipLodBias = true;
#endif

        // Generate summary string for legacy compatibility
        char summaryBuffer[1024];
        snprintf( summaryBuffer, sizeof( summaryBuffer ),
            "Device: %s Vulkan: %s Type: %s Queues: %s NVRHI: Active Extensions: %u",
            props2.properties.deviceName,
            g_vhDeviceInfo.apiVersion.c_str(),
            g_vhDeviceInfo.name.c_str(),
            g_vhDeviceInfo.queues.c_str(),
            g_vulkanEnabledExtensionCount
        );
        g_vhDeviceInfo.summary = std::string( summaryBuffer );
    }

vrhi_init_post_device:
    // Primary Swapchain Creation
    {
        g_vhFrameIndex = 0;

        vhSwapchainID id = g_vhNextSwapchainID++;
        vhSwapchain& sc = g_vhSwapchains[id];
        sc.id = id;
        sc.surface = primarySurface;
        sc.hdrMode = g_vhInit.scrgb ? 2 : ( g_vhInit.hdr10 ? 1 : 0 );

        if ( g_vhNullMode )
        {
            VRHI_LOG( "    Null mode: skipping swapchain creation\n" );
            sc.isHeadless = true;
            sc.windowSize = g_vhInit.resolution;
            vhSwapchainResizeHeadless_Internal( sc, g_vhInit.resolution.x, g_vhInit.resolution.y );
        }
        else if ( g_vhInit.headless )
        {
            if ( !quiet ) VRHI_LOG( "    Headless mode: allocating backbuffer\n" );
            sc.isHeadless = true;
            vhSwapchainResizeHeadless_Internal( sc, g_vhInit.resolution.x, g_vhInit.resolution.y );
        }
        else
        {
            // A zero resolution keeps the surface or layer for the HDR queries; vhResize() creates the first backbuffer.
            const bool deferred = g_vhInit.resolution.x <= 0 || g_vhInit.resolution.y <= 0;
            if ( g_vhInit.useMetal )
            {
                sc.metalLayer = vhGetMetalLayer( g_vhInit.windowHandle, g_vhInit.macOSWindowIsNSView );
                if ( sc.metalLayer )
                {
                    sc.isMinimized = true;
                    if ( !deferred )
                    {
                        if ( !quiet ) VRHI_LOG( "    Creating Metal swapchain...\n" );
                        sc.isMinimized = !vhSwapchainCreateMetal_Internal( sc, sc.hdrMode, g_vhInit.resolution.x, g_vhInit.resolution.y );
                    }
                }
                else
                {
                    if ( !quiet ) VRHI_LOG( "    No window handle: allocating headless backbuffer\n" );
                    sc.isHeadless = true;
                    vhSwapchainResizeHeadless_Internal( sc, g_vhInit.resolution.x, g_vhInit.resolution.y );
                }
            }
            else
            {
                sc.isMinimized = true;
                if ( !deferred )
                {
                    if ( !quiet ) VRHI_LOG( "    Creating Swapchain...\n" );
                    if ( vhSwapchainCreate_Internal( sc, sc.hdrMode, g_vhInit.resolution.x, g_vhInit.resolution.y ) )
                    {
                        sc.isMinimized = false;
                        sc.currentSwapchainIndex = 0;

                        int imageCount = ( int ) sc.images.size();
                        if ( !g_vhInit.vsync )
                        {
                            g_vhFramesInFlight = imageCount;
                            if ( g_vhFramesInFlight > VRHI_MAX_FRAMES_INFLIGHT ) g_vhFramesInFlight = VRHI_MAX_FRAMES_INFLIGHT;
                        }
                        sc.acquireSemaphoreIndex = 0;
                        VkResult acqResult = vkAcquireNextImageKHR( g_vulkanDevice, sc.swapchain, UINT64_MAX,
                            sc.acquireSemaphores[sc.acquireSemaphoreIndex], VK_NULL_HANDLE, &sc.currentSwapchainIndex );
                        if ( acqResult != VK_SUCCESS && acqResult != VK_SUBOPTIMAL_KHR )
                            VRHI_LOG( "Warning: Initial acquire returned %d.\n", acqResult );
                    }
                }
            }
        }
        g_vhPrimarySwapchain = id;
    }

    // Initialise frame instances
    g_vhFrameInstances.clear();
    if ( !g_vhInit.headless && !g_vhNullMode )
    {
        g_vhFrameInstances.resize( g_vhFramesInFlight, 0 );
    }

    vhInitDummyResources();

    // Create RHI Command Buffer Thread
    if ( !quiet ) VRHI_LOG( "    Creating RHI Thread...\n" );

    vhBackendInit();
    g_vhCmdsQuit = false;
    g_vhCmdThreadReady = false;
    g_vhCmdThread = std::thread( vhBackendThreadEntry, g_vhInit.fnThreadInitCallback );
    while ( !g_vhCmdThreadReady ) { std::this_thread::yield(); }

    // Restore debugBlockWaitForBackend now that initialisation is complete
    g_vhInit.debugBlockWaitForBackend = originalDebugBlockWaitForBackend;
}

void vhShutdown( bool quiet )
{
    if ( !quiet ) VRHI_LOG( "Shutdown %s RHI ...\n", g_vhMetalDevice ? "Metal" : "Vulkan" );
    vhFinish();

    // Join RHI Command Buffer Thread
    if ( !quiet ) VRHI_LOG( "    Joining RHI Thread...\n" );
    g_vhCmdsQuit = true;
    g_vhCmdThread.join();
    g_vhCmdThreadReady = false;
    vhBackendShutdown();
    g_vhRenderDoc = nullptr;
    g_vhRenderDocVersion = 0;
    vhCmdListFlushAll();
    {
        // Release persistent command list handles now that no more recording can happen.
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        vhCmdListReleaseAll_DeviceStateLocked();
    }
    g_vhCmdArena.Shutdown();

    if ( g_vulkanDevice != VK_NULL_HANDLE )
    {
        if ( !quiet ) VRHI_LOG( "    Allowing Vulkan Device to finish...\n" );
        vkDeviceWaitIdle( g_vulkanDevice );
    }

    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        g_vhTimerScopes.clear();
        for ( auto& entry : s_timerQueries )
        {
            for ( auto& segment : entry.second.segments )
            {
                if ( segment.pool ) VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyQueryPool( g_vulkanDevice, segment.pool, nullptr );
            }
        }
        s_timerQueries.clear();
    }

    // Release cached references to swapchain images before destroying their views/images.
    vhPSOCacheShutdown();
    vhSamplerCacheShutdown();
    vhBindingSetCacheClear();
    vhFBOCacheReset();
    for ( int i = 0; i < VRHI_MAX_FRAMES_INFLIGHT; i++ ) g_vhDevice->runGarbageCollection();

    // Destroy all swapchains (live secondaries + primary)
    for ( auto& [id, sc] : g_vhSwapchains )
        vhSwapchainDestroy_Internal( sc );
    g_vhSwapchains.clear();
    g_vhPrimarySwapchain = VRHI_INVALID_SWAPCHAIN;
    // g_vhNextSwapchainID is intentionally not reset — keeps IDs monotonic across
    // re-init so a stale ID from a prior session cannot alias a new entity.

    // Clear resources
    if ( !quiet ) VRHI_LOG( "    Clearing resources...\n" );
    {
        std::lock_guard< std::mutex > lock( g_vhTextureIDListMutex );
        g_vhTextureIDList.purge();
        g_vhTextureIDValid.clear();
    }
    g_vhHeapIDList.purge();
    vhShutdownDummyResources();

    if ( !quiet ) VRHI_LOG( "    Destroying NVRHI Device...\n" );
    for ( int i = 0; i < VRHI_MAX_FRAMES_INFLIGHT; i++ ) g_vhDevice->runGarbageCollection();
    g_vhDevice = nullptr;
    g_vhVulkanDevice = nullptr;
    g_vhMetalDevice = nullptr;
    g_vhDeviceInfo.samplerFilterMinmax = false;

    if ( g_vulkanDevice != VK_NULL_HANDLE )
    {
        if ( !quiet ) VRHI_LOG( "    Destroying Vulkan Device...\n" );
        vkDestroyDevice( g_vulkanDevice, nullptr );
        g_vulkanDevice = VK_NULL_HANDLE;
    }

    if ( g_vulkanDebugMessenger != VK_NULL_HANDLE )
    {
        if ( !quiet ) VRHI_LOG( "    Destroying Vulkan Debug Messenger...\n" );
        auto func = ( PFN_vkDestroyDebugUtilsMessengerEXT ) vkGetInstanceProcAddr( g_vulkanInstance, "vkDestroyDebugUtilsMessengerEXT" );
        if ( func ) func( g_vulkanInstance, g_vulkanDebugMessenger, nullptr );
        g_vulkanDebugMessenger = VK_NULL_HANDLE;
    }

    if ( g_vulkanInstance != VK_NULL_HANDLE )
    {
        if ( !quiet ) VRHI_LOG( "    Destroying Vulkan Instance...\n" );
        vkDestroyInstance( g_vulkanInstance, nullptr );
        g_vulkanInstance = VK_NULL_HANDLE;
    }

    g_vhDeviceInfo.subgroupStages = nvrhi::ShaderType::None;
    g_vhDeviceInfo.subgroupOperations = 0;
    g_vhNullMode = false;
}

bool vhGetPSOCache( std::vector< uint8_t >& outData, bool flush )
{
    outData.clear();
    if ( g_vhNullMode || !g_vhDevice ) return false;
    if ( flush ) vhFinish();
    std::atomic<bool> fence = false;
    vhGetPSOCacheInternal( &fence, &outData, nullptr );
    fence.wait( false, std::memory_order_acquire );
    return !outData.empty();
}

size_t vhGetPSOCacheSize()
{
    if ( g_vhNullMode || !g_vhDevice ) return 0;
    std::atomic<bool> fence = false;
    size_t size = 0;
    vhGetPSOCacheInternal( &fence, nullptr, &size );
    fence.wait( false, std::memory_order_acquire );
    return size;
}

vhPSOCacheKey vhGetPSOCacheKey()
{
    vhPSOCacheKey key = {};
    if ( g_vhNullMode || g_vulkanPhysicalDevice == VK_NULL_HANDLE ) return key;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties( g_vulkanPhysicalDevice, &props );
    memcpy( key.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE );
    key.vendorID      = props.vendorID;
    key.deviceID      = props.deviceID;
    key.driverVersion = props.driverVersion;
    key.apiVersion    = props.apiVersion;
    return key;
}

VkResult vhWaitForPresentKHR( uint64_t presentId, uint64_t timeoutNs )
{
    if ( !g_vhPresentWaitEnabled ) return VK_ERROR_EXTENSION_NOT_PRESENT;
    static PFN_vkWaitForPresentKHR s_fn =
        ( PFN_vkWaitForPresentKHR ) vkGetDeviceProcAddr( g_vulkanDevice, "vkWaitForPresentKHR" );
    if ( !s_fn ) return VK_ERROR_EXTENSION_NOT_PRESENT;
    auto it = g_vhSwapchains.find( g_vhPrimarySwapchain );
    if ( it == g_vhSwapchains.end() ) return VK_ERROR_INITIALIZATION_FAILED;
    return s_fn( g_vulkanDevice, it->second.swapchain, presentId, timeoutNs );
}

vhMemoryStats vhStatsMemory()
{
    vhMemoryStats stats = {};
    
    if ( !g_vhDevice || g_vhNullMode )
    {
        if ( !g_vhDevice ) VRHI_ERR( "vhStatsMemory(): Device not initialised.\n" );
        return stats;
    }

    if ( g_vhInit.useMetal )
    {
        if ( !g_vhMetalDevice ) return stats;

        // Metal reports a single recommended working set size.
        stats.heapCount = 1;
        stats.heapSize[0] = g_vhMetalDevice->getNativeDeviceMemorySize();
        stats.heapBudget[0] = stats.heapSize[0];
        stats.heapUsage[0] = g_vhMetalDevice->getNativeAllocatedSize();
        stats.supported = true;
        return stats;
    }
    
    // Basic memory properties are always available
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties( g_vulkanPhysicalDevice, &memProps );
    stats.heapCount = memProps.memoryHeapCount;
    
    for ( uint32_t i = 0; i < memProps.memoryHeapCount; ++i )
    {
        stats.heapSize[i] = memProps.memoryHeaps[i].size;
    }
    
    // If VK_EXT_memory_budget is enabled, query budget information
    if ( g_vhMemoryBudgetEnabled )
    {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budgetProps = { 
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT 
        };
        VkPhysicalDeviceMemoryProperties2 memProps2 = { 
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 
        };
        memProps2.pNext = &budgetProps;
        
        vkGetPhysicalDeviceMemoryProperties2( g_vulkanPhysicalDevice, &memProps2 );
        
        for ( uint32_t i = 0; i < stats.heapCount; ++i )
        {
            stats.heapBudget[i] = budgetProps.heapBudget[i];
            stats.heapUsage[i] = budgetProps.heapUsage[i];
        }
        stats.supported = true;
    }
    
    return stats;
}

vhRenderStats vhGetStats()
{
    return g_vhLastFrameStats;
}

vhResourceBreakdown vhStatsBreakdown()
{
    if ( !g_vhDevice )
    {
        VRHI_ERR( "vhStatsBreakdown(): Device not initialised.\n" );
        return {};
    }
    vhResourceBreakdown out = vhBackendQueryStatsBreakdown();
    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    out.timerQueryCount = ( uint32_t ) s_timerQueries.size();
    return out;
}
 
uint64_t vhGetFrameNumber()
{
    return g_vhFrameCount.load();
}

void vhGetSubgroupSupport( const VkPhysicalDeviceSubgroupProperties& props, nvrhi::ShaderType& stages, uint32_t& operations )
{
    stages = nvrhi::ShaderType::None;
    operations = 0;
    if ( !props.subgroupSize || !( props.supportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT ) ) return;

    if ( props.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT ) stages = stages | nvrhi::ShaderType::Compute;
    if ( props.supportedStages & VK_SHADER_STAGE_VERTEX_BIT ) stages = stages | nvrhi::ShaderType::Vertex;
    if ( props.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT ) stages = stages | nvrhi::ShaderType::Pixel;
    if ( stages == nvrhi::ShaderType::None ) return;

    operations = VRHI_SUBGROUP_BASIC;
    if ( props.supportedOperations & VK_SUBGROUP_FEATURE_VOTE_BIT ) operations |= VRHI_SUBGROUP_VOTE;
    if ( props.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT ) operations |= VRHI_SUBGROUP_ARITHMETIC;
    if ( props.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT ) operations |= VRHI_SUBGROUP_BALLOT;
    if ( props.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT ) operations |= VRHI_SUBGROUP_SHUFFLE;
    if ( props.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT ) operations |= VRHI_SUBGROUP_SHUFFLE_RELATIVE;

    // Without quadOperationsInAllStages, only compute and fragment shaders can use quads.
    if ( ( props.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT ) &&
        ( props.quadOperationsInAllStages || !( stages & nvrhi::ShaderType::Vertex ) ) )
        operations |= VRHI_SUBGROUP_QUAD;
}

bool vhQueryFeatureSupport_Internal( nvrhi::Feature feature, void* pInfo, size_t infoSize )
{
    // WARNING: g_nvRHIStateMutex must be held before calling this
    if ( !g_vhDevice )
    {
        VRHI_ERR( "vhQueryFeatureSupport_Internal(): Device not initialised.\n" );
        return false;
    }
    return g_vhDevice->queryFeatureSupport( feature, pInfo, infoSize );
}

nvrhi::FormatSupport vhQueryFormatSupport_Internal( nvrhi::Format format )
{
    // WARNING: g_nvRHIStateMutex must be held before calling this
    if ( !g_vhDevice )
    {
        VRHI_ERR( "vhQueryFormatSupport_Internal(): Device not initialised.\n" );
        return nvrhi::FormatSupport::None;
    }
    return g_vhDevice->queryFormatSupport( format );
}

bool vhQueryFeatureSupport( nvrhi::Feature feature, void* pInfo, size_t infoSize )
{
    if ( !g_vhDevice )
    {
        VRHI_ERR( "vhQueryFeatureSupport(): Device not initialised.\n" );
        return false;
    }
    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    return g_vhDevice->queryFeatureSupport( feature, pInfo, infoSize );
}

nvrhi::FormatSupport vhQueryFormatSupport( nvrhi::Format format )
{
    if ( !g_vhDevice )
    {
        VRHI_ERR( "vhQueryFormatSupport(): Device not initialised.\n" );
        return nvrhi::FormatSupport::None;
    }
    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    return g_vhDevice->queryFormatSupport( format );
}

bool vhIsSamplerMinMaxSupported( nvrhi::Format format )
{
    if ( !g_vhDeviceInfo.samplerFilterMinmax ) return false;
    if ( format >= nvrhi::Format::COUNT ) return false;

    const VkFormat vkFormat = nvrhi::vulkan::convertFormat( format );
    if ( vkFormat == VK_FORMAT_UNDEFINED ) return false;

    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    VkFormatProperties props = {};
    vkGetPhysicalDeviceFormatProperties( g_vulkanPhysicalDevice, vkFormat, &props );
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT;
    return ( props.optimalTilingFeatures & required ) == required;
}

void vhDispatch( vhStateId stateID, glm::uvec3 workGroupCount )
{
    g_vhDispatchCallsAccumulator.fetch_add( 1, std::memory_order_relaxed );
    VIDL_vhDispatch* cmd = vhCmdAlloc<VIDL_vhDispatch>( stateID, workGroupCount );
    vhCmdEnqueue( cmd );
}

void vhDispatchIndirect( vhStateId stateID, vhBuffer indirectBuffer, uint64_t byteOffset )
{
    if ( byteOffset % 4 != 0 )
    {
        VRHI_ERR( "vhDispatchIndirect() : byteOffset %llu must be 4-byte aligned!\n", byteOffset );
        return;
    }
    g_vhDispatchCallsAccumulator.fetch_add( 1, std::memory_order_relaxed );
    VIDL_vhDispatchIndirect* cmd = vhCmdAlloc<VIDL_vhDispatchIndirect>( stateID, indirectBuffer, byteOffset );
    vhCmdEnqueue( cmd );
}

void vhDraw( vhStateId state, uint32_t vertexCount, uint32_t instanceCount, uint32_t startVertexLocation, uint32_t startInstanceLocation )
{
    vhDraw( state, vertexCount, instanceCount, startVertexLocation, startInstanceLocation, 0 );
}

void vhDraw( vhStateId state, uint32_t vertexCount, uint32_t instanceCount, uint32_t startVertexLocation, uint32_t startInstanceLocation, uint32_t flags )
{
    if ( !vhValidDrawColorActions( flags ) )
    {
        VRHI_ERR( "vhDraw(): Invalid colour attachment action flags\n" );
        return;
    }

    g_vhDrawCallsAccumulator.fetch_add( instanceCount, std::memory_order_relaxed );
    vhDrawCommonInternal(
        state,
        flags,
        vertexCount,
        instanceCount,
        startVertexLocation,
        0, // startIndexLocation
        startInstanceLocation,
        0  // drawCount
    );
}

void vhDrawIndexed( vhStateId state, uint32_t indexCount, uint32_t instanceCount, uint32_t startIndexLocation, int32_t baseVertexLocation, uint32_t startInstanceLocation )
{
    g_vhDrawCallsAccumulator.fetch_add( instanceCount, std::memory_order_relaxed );
    vhDrawCommonInternal(
        state,
        VRHI_DRAW_INDEXED,
        indexCount, // vertexCount acts as indexCount for indexed draws
        instanceCount,
        ( uint32_t ) baseVertexLocation, // startVertexLocation acts as baseVertexLocation for indexed
        startIndexLocation,
        startInstanceLocation,
        0 // drawCount
    );
}


void vhDrawIndirect( vhStateId state, uint32_t drawCount )
{
    g_vhDrawCallsAccumulator.fetch_add( 1, std::memory_order_relaxed );
    vhDrawCommonInternal(
        state,
        VRHI_DRAW_INDIRECT,
        0, 0, 0, 0, 0, // unused direct args
        drawCount
    );
}

void vhDrawIndexedIndirect( vhStateId state, uint32_t drawCount )
{
    g_vhDrawCallsAccumulator.fetch_add( 1, std::memory_order_relaxed );
    vhDrawCommonInternal(
        state,
        VRHI_DRAW_INDEXED | VRHI_DRAW_INDIRECT,
        0, 0, 0, 0, 0, // unused direct args
        drawCount
    );
}

void vhDrawIndexedIndirectCount( vhStateId state, uint32_t maxDrawCount )
{
    g_vhDrawCallsAccumulator.fetch_add( 1, std::memory_order_relaxed );
    vhDrawCommonInternal(
        state,
        VRHI_DRAW_INDEXED | VRHI_DRAW_INDIRECT | VRHI_DRAW_INDIRECT_COUNT,
        0, 0, 0, 0, 0, // unused direct args
        maxDrawCount
    );
}

void vhClear( vhStateId state, uint16_t clearFlags )
{
    VIDL_vhClear* cmd = vhCmdAlloc<VIDL_vhClear>( state, clearFlags );
    vhCmdEnqueue( cmd );
}

void vhPrecompilePSO(
    vhProgram program,
    uint64_t stateFlags,
    const vhVertexLayout& vertexLayout,
    const std::vector< nvrhi::Format >& colorFormats,
    nvrhi::Format depthFormat,
    uint32_t sampleCount
)
{
    if ( program.empty() )
        return;
    if ( sampleCount == 0 )
    {
        VRHI_ERR( "vhPrecompilePSO(): sampleCount must be > 0\n" );
        return;
    }

    VIDL_vhPrecompilePSO* cmd = vhCmdAlloc< VIDL_vhPrecompilePSO >(
        std::move( program ),
        stateFlags,
        vertexLayout,
        colorFormats,
        depthFormat,
        sampleCount
    );
    vhCmdEnqueue( cmd, false );
}

void vhBlitBuffer( vhBuffer dst, vhBuffer src, uint64_t dstOffset, uint64_t srcOffset, uint64_t size )
{
    VIDL_vhBlitBuffer* cmd = vhCmdAlloc<VIDL_vhBlitBuffer>( dst, src, dstOffset, srcOffset, size );
    vhCmdEnqueue( cmd );
}

void vhFlushInternal( std::atomic<bool>* fence, bool waitForGPU )
{
    // Fence memory must be valid until signaled! 
    // Usually stack memory of the caller waiting on it.
    VIDL_vhFlushInternal* cmd = vhCmdAlloc<VIDL_vhFlushInternal>( fence, waitForGPU );
    vhCmdEnqueue( cmd, false );
}

void vhGetPSOCacheInternal( std::atomic<bool>* fence, std::vector<uint8_t>* outData, size_t* outSize )
{
    // Pointers must be valid until signaled!
    // Usually stack memory of the caller waiting on it.
    VIDL_vhGetPSOCacheInternal* cmd = vhCmdAlloc<VIDL_vhGetPSOCacheInternal>( fence, outData, outSize );
    vhCmdEnqueue( cmd, false );
}

void vhFlush( bool wait )
{
    VRHI_PROFILE_FUNCTION();
    std::atomic<bool> fence = false;
    vhFlushInternal( wait ? &fence : nullptr, false );

    if ( wait )
    {
        vhProfile( "vhFlush_Wait", true );
        fence.wait( false, std::memory_order_acquire );
        vhProfile( "vhFlush_Wait", false );
    }
}

void vhFinish()
{
    VRHI_PROFILE_FUNCTION();
    std::atomic<bool> fence = false;
    vhFlushInternal( &fence, true );

    vhProfile( "vhFinish_Wait", true );
    fence.wait( false, std::memory_order_acquire );
    vhProfile( "vhFinish_Wait", false );
}

void vhExecuteNative( vhNativeExecuteFn fn, void* user, uint32_t frameIndex, const std::vector< vhNativeResource >& resources )
{
    vhCmdEnqueue( vhCmdAlloc< VIDL_vhExecuteNative >( fn, user, frameIndex, vhArenaCopySpan( resources ) ) );
}

VkDevice vhGetVkDevice()
{
    return g_vulkanDevice;
}

VkPhysicalDevice vhGetVkPhysicalDevice()
{
    return g_vulkanPhysicalDevice;
}

VkInstance vhGetVkInstance()
{
    return g_vulkanInstance;
}

vhNativeDeviceLock::vhNativeDeviceLock()
{
    g_nvRHIStateMutex.lock();
}

vhNativeDeviceLock::~vhNativeDeviceLock()
{
    g_nvRHIStateMutex.unlock();
}

void vhBeginMarker( const std::string& name )
{
    if ( !g_vhInit.markers ) return;
    VIDL_vhBeginMarker* cmd = vhCmdAlloc<VIDL_vhBeginMarker>( name );
    vhCmdEnqueue( cmd );
}

void vhEndMarker()
{
    if ( !g_vhInit.markers ) return;
    VIDL_vhEndMarker* cmd = vhCmdAlloc<VIDL_vhEndMarker>();
    vhCmdEnqueue( cmd );
}

void vhCaptureStart( const std::string& title )
{
    if ( !g_vhRenderDoc ) return;
    VIDL_vhCaptureStart* cmd = vhCmdAlloc<VIDL_vhCaptureStart>( title );
    vhCmdEnqueue( cmd );
}

void vhCaptureEnd( const std::string& comments, bool discard )
{
    if ( !g_vhRenderDoc ) return;
    VIDL_vhCaptureEnd* cmd = vhCmdAlloc<VIDL_vhCaptureEnd>( comments, discard );
    vhCmdEnqueue( cmd );
}

void vhResizeCleanup()
{
    VIDL_vhResizeCleanup* cmd = vhCmdAlloc<VIDL_vhResizeCleanup>();
    vhCmdEnqueue( cmd );
}

void vhBeginTimerQuery( vhTimerID timerID, bool pipelineStatistics )
{
    VIDL_vhBeginTimerQuery* cmd = vhCmdAlloc<VIDL_vhBeginTimerQuery>( timerID, pipelineStatistics );
    vhCmdEnqueue( cmd );
}

void vhEndTimerQuery( vhTimerID timerID )
{
    VIDL_vhEndTimerQuery* cmd = vhCmdAlloc<VIDL_vhEndTimerQuery>( timerID );
    vhCmdEnqueue( cmd );
}

float vhGetTimerQueryTime( vhTimerID timerID )
{
    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    auto it = s_timerQueries.find( timerID );
    return it != s_timerQueries.end() ? it->second.lastQueryTime : 0.0f;
}

static VkQueryPool vhCreatePipelineQueryPool_DeviceStateLocked()
{
    VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    info.queryCount = VRHI_MAX_FRAMES_INFLIGHT;
    info.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;

    VkQueryPool pool = VK_NULL_HANDLE;
    VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateQueryPool( g_vulkanDevice, &info, nullptr, &pool );
    if ( result != VK_SUCCESS )
    {
        VRHI_ERR( "vhBeginTimerQuery(): vkCreateQueryPool failed (%d)\n", result );
        return VK_NULL_HANDLE;
    }
    return pool;
}

static VkCommandBuffer vhTimerCommandBuffer_DeviceStateLocked( nvrhi::ICommandList* cmdlist )
{
    cmdlist->commitBarriers();
    cmdlist->clearState();
    return ( VkCommandBuffer ) cmdlist->getNativeObject( nvrhi::ObjectTypes::VK_CommandBuffer ).pointer;
}

static void vhBeginTimerSegment_DeviceStateLocked( nvrhi::ICommandList* cmdlist, const vhTimerScope& scope )
{
    auto& query = *scope.query;
    auto& sample = query.samples[scope.index];
    if ( sample.segments == query.segments.size() ) query.segments.emplace_back();
    auto& segment = query.segments[sample.segments];
    auto& timer = segment.timers[scope.index];
    if ( !timer ) timer = g_vhDevice->createTimerQuery();
    auto& completion = query.completion[scope.index];
    if ( timer && !completion ) completion = g_vhDevice->createEventQuery();
    if ( !timer || !completion )
    {
        sample.discard = true;
        return;
    }
    if ( sample.stats.hasPipelineStatistics && !segment.pool ) segment.pool = vhCreatePipelineQueryPool_DeviceStateLocked();
    if ( sample.stats.hasPipelineStatistics && !segment.pool )
    {
        sample.discard = true;
        return;
    }

    sample.segments++;
    g_vhDevice->resetTimerQuery( timer );
    cmdlist->beginTimerQuery( timer );
    if ( sample.stats.hasPipelineStatistics )
    {
        VkCommandBuffer cmd = vhTimerCommandBuffer_DeviceStateLocked( cmdlist );
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdResetQueryPool( cmd, segment.pool, scope.index, 1 );
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBeginQuery( cmd, segment.pool, scope.index, 0 );
    }
}

static void vhEndTimerSegment_DeviceStateLocked( nvrhi::ICommandList* cmdlist, const vhTimerScope& scope )
{
    auto& sample = scope.query->samples[scope.index];
    if ( sample.discard ) return;
    auto& segment = scope.query->segments[sample.segments - 1];
    if ( sample.stats.hasPipelineStatistics )
    {
        VkCommandBuffer cmd = vhTimerCommandBuffer_DeviceStateLocked( cmdlist );
        VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdEndQuery( cmd, segment.pool, scope.index );
    }
    cmdlist->endTimerQuery( segment.timers[scope.index] );
}

void vhSuspendTimers_DeviceStateLocked( nvrhi::ICommandList* cmdlist )
{
    for ( auto& scope : g_vhTimerScopes )
        if ( !scope.ended ) vhEndTimerSegment_DeviceStateLocked( cmdlist, scope );
}

void vhSubmitTimers_DeviceStateLocked( uint64_t instance )
{
    // Only scopes still open after this submission resume on the next graphics list.
    std::erase_if( g_vhTimerScopes, [instance]( const vhTimerScope& scope )
    {
        auto& sample = scope.query->samples[scope.index];
        if ( instance )
        {
            auto& completion = scope.query->completion[scope.index];
            g_vhDevice->resetEventQuery( completion );
            g_vhDevice->setEventQuery( completion, nvrhi::CommandQueue::Graphics );
        }
        else
        {
            // Earlier segments may still be in flight. Retire them, but never publish a prefix.
            if ( !sample.discard ) sample.segments--;
            sample.discard = true;
        }
        if ( !scope.ended && !sample.discard ) return false;
        if ( !scope.ended ) scope.query->skipEnd = true;
        sample.submitted = true;
        return true;
    } );
}

void vhResumeTimers_DeviceStateLocked( nvrhi::ICommandList* cmdlist )
{
    for ( auto& scope : g_vhTimerScopes ) vhBeginTimerSegment_DeviceStateLocked( cmdlist, scope );
}

static bool vhResolveTimer_DeviceStateLocked( vhTimerQuery& query, uint32_t index )
{
    auto& sample = query.samples[index];
    if ( sample.resolved ) return true;
    if ( !sample.submitted ) return false;

    // The previous results can remain available until the GPU executes this sample's reset.
    if ( sample.segments && !g_vhDevice->pollEventQuery( query.completion[index] ) ) return false;
    for ( uint32_t i = 0; i < sample.segments; i++ )
    {
        if ( !g_vhDevice->pollTimerQuery( query.segments[i].timers[index] ) ) return false;
    }

    // Do not consume any timestamp until all the counters for this interval are ready.
    vhGPUStats stats = sample.stats;
    if ( stats.hasPipelineStatistics && !sample.discard )
    {
        for ( uint32_t i = 0; i < sample.segments; i++ )
        {
            uint64_t values[4];
            VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetQueryPoolResults( g_vulkanDevice, query.segments[i].pool, index, 1,
                sizeof( values ), values, sizeof( values ), VK_QUERY_RESULT_64_BIT );
            if ( result == VK_NOT_READY ) return false;
            if ( result != VK_SUCCESS )
            {
                VRHI_ERR( "vhGetGPUStats(): vkGetQueryPoolResults failed (%d)\n", result );
                sample.discard = true;
                break;
            }
            // Vulkan returns the enabled statistics in ascending bit order.
            stats.inputPrimitives += values[0];
            stats.vertexInvocations += values[1];
            stats.fragmentInvocations += values[2];
            stats.computeInvocations += values[3];
        }
    }
    if ( !sample.discard )
    {
        for ( uint32_t i = 0; i < sample.segments; i++ )
            stats.time += g_vhDevice->getTimerQueryTime( query.segments[i].timers[index] );
        sample.stats = stats;
        query.lastQueryTime = stats.time;
    }
    sample.resolved = true;
    return true;
}

bool vhBeginTimerQuery_DeviceStateLocked( vhTimerID timerID, bool pipelineStatistics )
{
    auto& query = s_timerQueries[timerID];
    bool counters = pipelineStatistics && g_vhDeviceInfo.pipelineStatistics;
    for ( auto& scope : g_vhTimerScopes )
    {
        if ( scope.ended ) continue;
        if ( scope.query == &query )
        {
            VRHI_ERR( "vhBeginTimerQuery(): Timer ID %llu is already active.\n", ( unsigned long long ) timerID );
            return false;
        }
        if ( scope.query->samples[scope.index].stats.hasPipelineStatistics ) counters = false;
    }

    // Update the legacy time cache without consuming the samples kept for vhGetGPUStats.
    for ( uint32_t i = 0; i < query.count; i++ )
        if ( !vhResolveTimer_DeviceStateLocked( query, ( query.head + i ) % VRHI_MAX_FRAMES_INFLIGHT ) ) break;
    if ( query.count == VRHI_MAX_FRAMES_INFLIGHT )
    {
        if ( !query.samples[query.head].resolved )
        {
            query.skipEnd = true;
            return false;
        }
        query.head = ( query.head + 1 ) % VRHI_MAX_FRAMES_INFLIGHT;
        query.count--;
    }

    auto cmdlist = vhCmdListGet_DeviceStateLocked();
    uint32_t index = ( query.head + query.count ) % VRHI_MAX_FRAMES_INFLIGHT;
    auto& sample = query.samples[index];
    sample = {};
    sample.stats.hasPipelineStatistics = counters;
    vhTimerScope scope = { &query, index };
    vhBeginTimerSegment_DeviceStateLocked( cmdlist, scope );
    query.skipEnd = sample.discard;
    if ( sample.discard ) return false;
    query.count++;
    g_vhTimerScopes.push_back( scope );
    return counters;
}

bool vhEndTimerQuery_DeviceStateLocked( vhTimerID timerID )
{
    auto it = s_timerQueries.find( timerID );
    if ( it != s_timerQueries.end() )
    {
        auto& query = it->second;
        if ( query.skipEnd )
        {
            query.skipEnd = false;
            // Do not retain an ID if the first timer could not be created.
            if ( !query.completion[0] ) s_timerQueries.erase( it );
            return false;
        }
        for ( auto scope = g_vhTimerScopes.begin(); scope != g_vhTimerScopes.end(); ++scope )
        {
            if ( scope->ended || scope->query != &query ) continue;
            auto& sample = query.samples[scope->index];
            // A flush immediately before end already recorded the final timestamp.
            const auto graphics = ( uint64_t ) nvrhi::CommandQueue::Graphics;
            if ( !g_vhCmdListOpen[graphics] )
            {
                sample.submitted = true;
                g_vhTimerScopes.erase( scope );
                return false;
            }
            vhEndTimerSegment_DeviceStateLocked( g_vhCmdLists[graphics], *scope );
            scope->ended = true;
            return sample.stats.hasPipelineStatistics;
        }
    }
    VRHI_ERR( "vhEndTimerQuery(): No active timer for ID %llu.\n", ( unsigned long long ) timerID );
    return false;
}

bool vhGetGPUStats( vhTimerID timerID, vhGPUStats& outStats )
{
    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    auto it = s_timerQueries.find( timerID );
    if ( it == s_timerQueries.end() ) return false;
    auto& query = it->second;
    while ( query.count && vhResolveTimer_DeviceStateLocked( query, query.head ) )
    {
        auto& sample = query.samples[query.head];
        query.head = ( query.head + 1 ) % VRHI_MAX_FRAMES_INFLIGHT;
        query.count--;
        if ( sample.discard ) continue;
        outStats = sample.stats;
        return true;
    }
    return false;
}

bool vhFrame()
{
    // Reset per-frame statistics
    g_vhLastFrameStats.drawCalls = g_vhDrawCallsAccumulator.exchange( 0 );
    g_vhLastFrameStats.dispatchCalls = g_vhDispatchCallsAccumulator.exchange( 0 );

    if ( g_vhInit.headless )
    {
        vhFlush();
        g_vhFrameCount++;
        return true;
    }

    auto it = g_vhSwapchains.find( g_vhPrimarySwapchain );
    if ( it == g_vhSwapchains.end() ) return false;
    vhSwapchain& primary = it->second;

    if ( primary.isHeadless || primary.isMinimized )
        return false;

    if ( g_vhInit.useMetal )
    {
        vhFlush( true );

        uint64_t primaryInstance = 0;
        auto* frameQuery = std::addressof( primary.metalFrameQueries[g_vhFrameIndex] );
        const bool acquired = vhSwapchainPresentAndAcquireMetal_Internal( primary, primaryInstance, frameQuery );
        if ( primaryInstance == 0 ) return false;
        g_vhFrameInstances[g_vhFrameIndex] = primaryInstance;

        g_vhFrameIndex = ( g_vhFrameIndex + 1 ) % g_vhFramesInFlight;

        // Wait on the CPU before reusing the next frame slot.
        if ( g_vhFrameInstances[g_vhFrameIndex] != 0 )
        {
            g_vhDevice->waitEventQuery( primary.metalFrameQueries[g_vhFrameIndex] );
        }

        if ( acquired ) g_vhFrameCount++;
        return acquired;
    }

    if ( primary.swapchain == VK_NULL_HANDLE )
        return false;

    // Drain backend so the main thread can use the same nvrhi command list for swapchain semaphore ops below.
    vhFlush( true );

    uint64_t primaryInstance = 0;
    if ( !vhSwapchainPresentAndAcquire_Internal( primary, primaryInstance ) )
        return false;
    g_vhFrameInstances[g_vhFrameIndex] = primaryInstance;

    // Advance Frame
    g_vhFrameIndex = ( uint32_t ) ( ( g_vhFrameIndex + 1 ) % g_vhFramesInFlight );

    // Wait for next frame's previous work via Vulkan timeline semaphore — kernel-blocks, no polling.
    uint64_t nextFrameInstance = g_vhFrameInstances[g_vhFrameIndex];
    if ( nextFrameInstance != 0 )
    {
        VkSemaphore queueSem;
        nvrhi::vulkan::IDevice* nvrhiDevice = g_vhVulkanDevice;
        {
            std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
            queueSem = nvrhiDevice->getQueueSemaphore( nvrhi::CommandQueue::Graphics );
        }
        VkSemaphoreWaitInfo waitInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
        waitInfo.semaphoreCount = 1;
        waitInfo.pSemaphores = &queueSem;
        waitInfo.pValues = &nextFrameInstance;
        vhProfile( "vhFrame_WaitSemaphore", true );
        vkWaitSemaphores( g_vulkanDevice, &waitInfo, UINT64_MAX );
        vhProfile( "vhFrame_WaitSemaphore", false );
    }

    g_vhFrameCount++;
    return true;
}

vhTexture vhGetBackbuffer()
{
    auto it = g_vhSwapchains.find( g_vhPrimarySwapchain );
    if ( it == g_vhSwapchains.end() ) return VRHI_INVALID_HANDLE;
    vhSwapchain& sc = it->second;
    if ( sc.isHeadless ) return sc.headlessBackbuffer;
    if ( sc.isMinimized || ( sc.swapchain == VK_NULL_HANDLE && !sc.metalDrawable ) ) return VRHI_INVALID_HANDLE;
    if ( sc.textures.empty() ) return VRHI_INVALID_HANDLE;
    return sc.textures[sc.currentSwapchainIndex];
}

glm::uvec2 vhGetWindowSize()
{
    auto it = g_vhSwapchains.find( g_vhPrimarySwapchain );
    if ( it == g_vhSwapchains.end() ) return glm::uvec2( 0, 0 );
    return it->second.windowSize;
}

static VkSurfaceFormatKHR vhPickSwapchainFormat( int hdrMode )
{
    if ( hdrMode == 2 )
        return { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT };
    if ( hdrMode == 1 )
        return { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT };
    return { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
}

bool vhIsSwapchainFormatSupported( const std::vector< VkSurfaceFormatKHR >& formats, int hdrMode )
{
    const VkSurfaceFormatKHR desired = vhPickSwapchainFormat( hdrMode );
    for ( const VkSurfaceFormatKHR& format : formats )
        if ( format.format == desired.format && format.colorSpace == desired.colorSpace )
            return true;
    return false;
}

static bool vhSurfaceHasSwapchainFormat( const vhSwapchain& sc, int hdrMode )
{
    uint32_t count = 0;
    VkResult result = vkGetPhysicalDeviceSurfaceFormatsKHR( g_vulkanPhysicalDevice, sc.surface, &count, nullptr );
    if ( result != VK_SUCCESS || count == 0 ) return false;
    std::vector< VkSurfaceFormatKHR > formats( count );
    // VK_INCOMPLETE leaves the unwritten entries zeroed, which match no pair.
    result = vkGetPhysicalDeviceSurfaceFormatsKHR( g_vulkanPhysicalDevice, sc.surface, &count, formats.data() );
    if ( result != VK_SUCCESS && result != VK_INCOMPLETE ) return false;
    return vhIsSwapchainFormatSupported( formats, hdrMode );
}

static bool vhIsHDRSupported( int hdrMode )
{
    if ( !g_vhDevice ) return false;
    auto it = g_vhSwapchains.find( g_vhPrimarySwapchain );
    if ( it == g_vhSwapchains.end() ) return false;
    vhSwapchain& sc = it->second;
    if ( sc.isHeadless ) return false;
    if ( g_vhInit.useMetal ) return sc.metalLayer && vhSwapchainSupportsHDRMetal_Internal( sc, hdrMode );
    return sc.surface != VK_NULL_HANDLE && vhSurfaceHasSwapchainFormat( sc, hdrMode );
}

bool vhIsHDR10Supported()
{
    return vhIsHDRSupported( 1 );
}

bool vhIsScRGBSupported()
{
    return vhIsHDRSupported( 2 );
}

static VkPresentModeKHR vhPickPresentMode()
{
    if ( g_vhInit.mailbox ) return VK_PRESENT_MODE_MAILBOX_KHR;
    return g_vhInit.vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
}

nvrhi::Format vhNvFormatFromVkFormat( VkFormat vkFormat )
{
    switch ( vkFormat )
    {
        case VK_FORMAT_B8G8R8A8_UNORM:           return nvrhi::Format::BGRA8_UNORM;
        case VK_FORMAT_R8G8B8A8_UNORM:           return nvrhi::Format::RGBA8_UNORM;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return nvrhi::Format::R10G10B10A2_UNORM;
        case VK_FORMAT_R16G16B16A16_SFLOAT:      return nvrhi::Format::RGBA16_FLOAT;
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32:  return nvrhi::Format::R11G11B10_FLOAT;
        default:                                 return nvrhi::Format::UNKNOWN;
    }
}

#if !defined(__APPLE__)
// vhInit rejects Metal on other platforms.
void* vhGetMetalLayer( void*, bool )
{
    return nullptr;
}

bool vhSwapchainCreateMetal_Internal( vhSwapchain&, int, int, int )
{
    return false;
}

bool vhSwapchainSupportsHDRMetal_Internal( vhSwapchain&, int )
{
    return false;
}

bool vhSwapchainPresentAndAcquireMetal_Internal( vhSwapchain&, uint64_t&, nvrhi::EventQueryHandle* )
{
    return false;
}

void vhSwapchainDestroyMetal_Internal( vhSwapchain& )
{
}
#endif

void vhSwapchainReleaseTexture( vhTexture texture )
{
    if ( texture == VRHI_INVALID_HANDLE ) return;
    g_vhCmdBackendState.UnregisterInternalTexture( texture );
    std::lock_guard< std::mutex > lock( g_vhTextureIDListMutex );
    if ( g_vhTextureIDValid.erase( texture ) != 0 )
        g_vhTextureIDList.release( texture );
}

bool vhSwapchainCreate_Internal( vhSwapchain& sc, int hdrMode, int width, int height )
{
    const VkSurfaceFormatKHR format = vhPickSwapchainFormat( hdrMode );
    if ( hdrMode != 0 && !vhSurfaceHasSwapchainFormat( sc, hdrMode ) )
    {
        VRHI_ERR( "vhSwapchainCreate_Internal(): Surface does not offer the %s format pair.\n", hdrMode == 2 ? "scRGB" : "HDR10" );
        return false;
    }

    // Build swapchain via vkb::SwapchainBuilder
    vkb::SwapchainBuilder builder( *g_vulkanBDevice, sc.surface );
    builder
        .set_desired_extent( width, height )
        .set_desired_format( format )
        .set_desired_present_mode( vhPickPresentMode() )
        .add_image_usage_flags( VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT )
        .set_old_swapchain( sc.swapchain );

    auto swapRet = builder.build();
    if ( !swapRet )
    {
        VRHI_LOG( "Failed to create swapchain: %s\n", swapRet.error().message().c_str() );
        return false;
    }
    vkb::Swapchain vkbSwapchain = swapRet.value();

    // vkb falls back to its first surface format when the desired pair is missing, so verify the HDR pair it chose.
    const bool hdrMismatch = hdrMode != 0 && ( vkbSwapchain.image_format != format.format || vkbSwapchain.color_space != format.colorSpace );
    if ( hdrMismatch )
        VRHI_ERR( "vhSwapchainCreate_Internal(): Swapchain came up as format %d/%d instead of the requested %s pair.\n",
            ( int ) vkbSwapchain.image_format, ( int ) vkbSwapchain.color_space, hdrMode == 2 ? "scRGB" : "HDR10" );

    if ( sc.swapchain != VK_NULL_HANDLE )
    {
        // Cached bindings and framebuffers retain references to old swapchain images.
        // Drop and collect them before destroying the old swapchain images.
        vhBindingSetCacheClear();
        vhFBOCacheReset();
        for ( int i = 0; i < VRHI_MAX_FRAMES_INFLIGHT; ++i ) g_vhDevice->runGarbageCollection();
    }

    for ( auto iv : sc.imageViews )
        vkDestroyImageView( g_vulkanDevice, iv, nullptr );
    sc.imageViews.clear();
    for ( vhTexture texture : sc.textures )
        vhSwapchainReleaseTexture( texture );
    sc.textures.clear();
    sc.nvrhiHandles.clear();

    if ( sc.swapchain != VK_NULL_HANDLE )
        vkDestroySwapchainKHR( g_vulkanDevice, sc.swapchain, nullptr );
    sc.swapchain = VK_NULL_HANDLE;

    if ( hdrMismatch )
    {
        // The build retired the old swapchain, so nothing remains to present until the next resize.
        vkDestroySwapchainKHR( g_vulkanDevice, vkbSwapchain.swapchain, nullptr );
        sc.isMinimized = true;
        return false;
    }

    sc.swapchain = vkbSwapchain.swapchain;
    sc.images = vkbSwapchain.get_images().value();
    sc.imageViews = vkbSwapchain.get_image_views().value();

    nvrhi::Format scFormat = vhNvFormatFromVkFormat( vkbSwapchain.image_format );
    if ( scFormat == nvrhi::Format::UNKNOWN )
    {
        VRHI_LOG( "vhSwapchainCreate_Internal: VkFormat %d not in wrap table; falling back to BGRA8_UNORM.\n",
            ( int ) vkbSwapchain.image_format );
        scFormat = nvrhi::Format::BGRA8_UNORM;
    }

    sc.nvrhiHandles.clear();
    for ( size_t i = 0; i < sc.images.size(); ++i )
    {
        vhTexture texID = vhAllocTexture();
        sc.textures.push_back( texID );

        nvrhi::TextureDesc tDesc;
        tDesc.width = vkbSwapchain.extent.width;
        tDesc.height = vkbSwapchain.extent.height;
        tDesc.format = scFormat;
        tDesc.initialState = nvrhi::ResourceStates::Present;
        tDesc.keepInitialState = true;
        tDesc.setIsRenderTarget( true );
        nvrhi::TextureHandle nvrhiHandle = g_vhDevice->createHandleForNativeTexture(
            nvrhi::ObjectTypes::VK_Image,
            nvrhi::Object( sc.images[i] ),
            tDesc
        );

        sc.nvrhiHandles.push_back( nvrhiHandle );
        g_vhCmdBackendState.RegisterInternalTexture( texID, nvrhiHandle, tDesc );
    }

    sc.windowSize = glm::uvec2( vkbSwapchain.extent.width, vkbSwapchain.extent.height );
    sc.colorSpace = vkbSwapchain.color_space;

    for ( auto sem : sc.acquireSemaphores )
    {
        if ( sem != VK_NULL_HANDLE )
            vkDestroySemaphore( g_vulkanDevice, sem, nullptr );
    }
    for ( auto sem : sc.presentSemaphores )
    {
        if ( sem != VK_NULL_HANDLE )
            vkDestroySemaphore( g_vulkanDevice, sem, nullptr );
    }

    int newImageCount = ( int ) sc.images.size();
    int acquireSemaphoreCount = std::min( std::max( newImageCount, ( int ) g_vhFramesInFlight ), VRHI_MAX_FRAMES_INFLIGHT );
    sc.acquireSemaphores.resize( acquireSemaphoreCount );
    sc.acquireInstances.assign( acquireSemaphoreCount, 0 );
    sc.presentSemaphores.resize( newImageCount );

    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for ( int i = 0; i < acquireSemaphoreCount; ++i )
        vkCreateSemaphore( g_vulkanDevice, &sci, nullptr, &sc.acquireSemaphores[i] );
    for ( int i = 0; i < newImageCount; ++i )
        vkCreateSemaphore( g_vulkanDevice, &sci, nullptr, &sc.presentSemaphores[i] );
    return true;
}

void vhSwapchainDestroy_Internal( vhSwapchain& sc )
{
    vhSwapchainReleaseTexture( sc.headlessBackbuffer );
    sc.headlessBackbuffer = VRHI_INVALID_HANDLE;
    sc.headlessBackbufferHandle = nullptr;

    if ( g_vhInit.useMetal )
    {
        vhSwapchainDestroyMetal_Internal( sc );
        return;
    }

    for ( auto sem : sc.acquireSemaphores )
    {
        if ( sem != VK_NULL_HANDLE )
            vkDestroySemaphore( g_vulkanDevice, sem, nullptr );
    }
    for ( auto sem : sc.presentSemaphores )
    {
        if ( sem != VK_NULL_HANDLE )
            vkDestroySemaphore( g_vulkanDevice, sem, nullptr );
    }
    sc.acquireSemaphores.clear();
    sc.acquireInstances.clear();
    sc.presentSemaphores.clear();

    for ( vhTexture texture : sc.textures )
        vhSwapchainReleaseTexture( texture );
    sc.nvrhiHandles.clear();
    sc.textures.clear();

    for ( auto iv : sc.imageViews )
        vkDestroyImageView( g_vulkanDevice, iv, nullptr );
    sc.imageViews.clear();
    if ( sc.swapchain != VK_NULL_HANDLE )
    {
        vkDestroySwapchainKHR( g_vulkanDevice, sc.swapchain, nullptr );
        sc.swapchain = VK_NULL_HANDLE;
    }

    if ( sc.surface != VK_NULL_HANDLE )
    {
        vkDestroySurfaceKHR( g_vulkanInstance, sc.surface, nullptr );
        sc.surface = VK_NULL_HANDLE;
    }
}

bool vhSwapchainPresentAndAcquire_Internal( vhSwapchain& sc, uint64_t& outInstance )
{
    if ( g_vhInit.useMetal )
    {
        return vhSwapchainPresentAndAcquireMetal_Internal( sc, outInstance );
    }

    if ( sc.isHeadless || sc.isMinimized || sc.swapchain == VK_NULL_HANDLE )
        return true;

    nvrhi::vulkan::IDevice* nvrhiDevice = g_vhVulkanDevice;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        auto cmdList = vhCmdListGet_DeviceStateLocked( nvrhi::CommandQueue::Graphics );
        if ( !sc.nvrhiHandles.empty() && sc.currentSwapchainIndex < sc.nvrhiHandles.size() )
        {
            cmdList->setTextureState( sc.nvrhiHandles[sc.currentSwapchainIndex], nvrhi::AllSubresources, nvrhi::ResourceStates::Present );
            cmdList->commitBarriers();
        }
        nvrhiDevice->queueWaitForSemaphore( nvrhi::CommandQueue::Graphics, sc.acquireSemaphores[sc.acquireSemaphoreIndex], 0 );
        nvrhiDevice->queueSignalSemaphore( nvrhi::CommandQueue::Graphics, sc.presentSemaphores[sc.currentSwapchainIndex], 0 );
        // Flush under the same lock so backend work cannot land in the submission between
        // the present barrier and the execution.
        outInstance = vhCmdListFlush_DeviceStateLocked( nvrhi::CommandQueue::Graphics );
    }
    sc.acquireInstances[sc.acquireSemaphoreIndex] = outInstance;

    VkPresentInfoKHR presentInfo = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &sc.presentSemaphores[sc.currentSwapchainIndex];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &sc.swapchain;
    presentInfo.pImageIndices = &sc.currentSwapchainIndex;

    VkResult res;
    bool needsRecreate = false;
    vhProfile( "vhFrame_Present", true );
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        res = vkQueuePresentKHR( g_vulkanGraphicsQueue, &presentInfo );
    }
    vhProfile( "vhFrame_Present", false );

    if ( res == VK_ERROR_OUT_OF_DATE_KHR )
        needsRecreate = true;
    else if ( res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR )
        return false;

    sc.acquireSemaphoreIndex = ( sc.acquireSemaphoreIndex + 1 ) % sc.acquireSemaphores.size();

    // VUID-vkAcquireNextImageKHR-semaphore-01779: the acquire semaphore being reused must be idle.
    uint64_t prevInstance = sc.acquireInstances[sc.acquireSemaphoreIndex];
    if ( prevInstance )
    {
        VkSemaphore queueSem;
        {
            std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
            queueSem = nvrhiDevice->getQueueSemaphore( nvrhi::CommandQueue::Graphics );
        }
        VkSemaphoreWaitInfo waitInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
        waitInfo.semaphoreCount = 1;
        waitInfo.pSemaphores = &queueSem;
        waitInfo.pValues = &prevInstance;
        vhProfile( "vhFrame_WaitSemaphore", true );
        vkWaitSemaphores( g_vulkanDevice, &waitInfo, UINT64_MAX );
        vhProfile( "vhFrame_WaitSemaphore", false );
    }

    // Acquire next image for this swapchain.
    uint32_t idx = 0;
    vhProfile( "vhFrame_AcquireNextImage", true );
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        res = vkAcquireNextImageKHR( g_vulkanDevice, sc.swapchain, UINT64_MAX,
            sc.acquireSemaphores[sc.acquireSemaphoreIndex], VK_NULL_HANDLE, &idx );
    }
    vhProfile( "vhFrame_AcquireNextImage", false );

    if ( res == VK_ERROR_OUT_OF_DATE_KHR )
        needsRecreate = true;
    else if ( res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR )
        return false;

    sc.currentSwapchainIndex = idx;

    if ( needsRecreate )
    {
        int w = ( int ) sc.windowSize.x;
        int h = ( int ) sc.windowSize.y;
        vhFinish();
        if ( !vhSwapchainCreate_Internal( sc, sc.hdrMode, w, h ) )
        {
            // The out-of-date swapchain cannot present; vhResize() is the way back.
            sc.isMinimized = true;
            return false;
        }
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        sc.acquireSemaphoreIndex = 0;
        vkAcquireNextImageKHR( g_vulkanDevice, sc.swapchain, UINT64_MAX,
            sc.acquireSemaphores[sc.acquireSemaphoreIndex], VK_NULL_HANDLE, &sc.currentSwapchainIndex );
    }
    return true;
}

void vhSwapchainResizeHeadless_Internal( vhSwapchain& sc, int width, int height )
{
    sc.headlessBackbufferHandle = nullptr;

    nvrhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = nvrhi::Format::BGRA8_UNORM;
    desc.initialState = nvrhi::ResourceStates::RenderTarget;
    desc.keepInitialState = true;
    desc.setIsRenderTarget( true );
    desc.debugName = "HeadlessBackbuffer";

    sc.headlessBackbufferHandle = g_vhDevice->createTexture( desc );

    if ( sc.headlessBackbuffer == VRHI_INVALID_HANDLE )
        sc.headlessBackbuffer = vhAllocTexture();

    g_vhCmdBackendState.RegisterInternalTexture( sc.headlessBackbuffer, sc.headlessBackbufferHandle, desc );
    sc.windowSize = glm::uvec2( width, height );
}

bool vhResize( int width, int height )
{
    if ( !g_vhDevice )
    {
        VRHI_ERR( "vhResize(): Device not initialised.\n" );
        return false;
    }

    if ( width <= 0 || height <= 0 )
    {
        VRHI_ERR( "vhResize(): Invalid dimensions %dx%d. Dimensions must be positive.\n", width, height );
        return false;
    }

    auto it = g_vhSwapchains.find( g_vhPrimarySwapchain );
    if ( it == g_vhSwapchains.end() ) return false;
    vhSwapchain& sc = it->second;

    const int hdrMode = g_vhInit.scrgb ? 2 : ( g_vhInit.hdr10 ? 1 : 0 );
    if ( !sc.isMinimized && sc.windowSize.x == ( uint32_t ) width && sc.windowSize.y == ( uint32_t ) height && sc.hdrMode == hdrMode )
        return true;

    if ( g_vhNullMode )
    {
        sc.hdrMode = hdrMode;
        sc.isMinimized = false;
        sc.windowSize = glm::uvec2( width, height );
        return true;
    }

    if ( sc.isHeadless )
    {
        vhSwapchainResizeHeadless_Internal( sc, width, height );
        sc.hdrMode = hdrMode;
        sc.isMinimized = false;
        return true;
    }

    if ( g_vhInit.useMetal )
    {
        vhFinish();
        if ( !vhSwapchainCreateMetal_Internal( sc, hdrMode, width, height ) ) return false;
        sc.hdrMode = hdrMode;
        return true;
    }

    VRHI_LOG( "Resizing swapchain to %dx%d\n", width, height );

    // Flush all commands and wait for GPU idle for safety
    vhFinish();

    if ( !vhSwapchainCreate_Internal( sc, hdrMode, width, height ) ) return false;
    sc.hdrMode = hdrMode;
    sc.isMinimized = false;
    sc.currentSwapchainIndex = 0;
    sc.acquireSemaphoreIndex = 0;
    vkAcquireNextImageKHR( g_vulkanDevice, sc.swapchain, UINT64_MAX,
        sc.acquireSemaphores[sc.acquireSemaphoreIndex], VK_NULL_HANDLE, &sc.currentSwapchainIndex );

    if ( !g_vhInit.vsync )
    {
        uint32_t framesInFlight = std::min( ( uint32_t ) sc.images.size(), ( uint32_t ) VRHI_MAX_FRAMES_INFLIGHT );
        if ( framesInFlight != g_vhFramesInFlight )
        {
            g_vhFramesInFlight = framesInFlight;
            g_vhFrameIndex %= g_vhFramesInFlight;
            g_vhFrameInstances.assign( g_vhFramesInFlight, 0 );
        }
    }

    VRHI_LOG( "Swapchain resized successfully to %dx%d\n", width, height );
    return true;
}

vhSwapchainID vhCreateSwapchain( void* windowHandle, void* displayHandle, int width, int height )
{
    if ( !g_vhDevice ) return VRHI_INVALID_SWAPCHAIN;

    vhFinish();

    vhSwapchainID id = g_vhNextSwapchainID++;
    vhSwapchain sc;
    sc.id = id;

    if ( g_vhNullMode )
    {
        sc.isHeadless = true;
        vhSwapchainResizeHeadless_Internal( sc, width, height );
        g_vhSwapchains[id] = std::move( sc );
        return id;
    }

    if ( g_vhInit.headless || !windowHandle )
    {
        sc.isHeadless = true;
        vhSwapchainResizeHeadless_Internal( sc, width, height );
        g_vhSwapchains[id] = std::move( sc );
        return id;
    }

    if ( g_vhInit.useMetal )
    {
        sc.metalLayer = vhGetMetalLayer( windowHandle, g_vhInit.macOSWindowIsNSView );
        if ( !sc.metalLayer )
        {
            VRHI_ERR( "vhCreateSwapchain(): No CAMetalLayer for the window handle\n" );
            return VRHI_INVALID_SWAPCHAIN;
        }

        if ( width <= 0 || height <= 0 )
        {
            sc.isMinimized = true;
        }
        else
        {
            if ( !vhSwapchainCreateMetal_Internal( sc, sc.hdrMode, width, height ) ) return VRHI_INVALID_SWAPCHAIN;
        }

        g_vhSwapchains[id] = std::move( sc );
        return id;
    }

    sc.surface = vhCreateSurface( g_vulkanInstance, windowHandle, displayHandle,
        false, g_vhInit.linuxUseWayland, g_vhInit.macOSWindowIsNSView, true );
    if ( sc.surface == VK_NULL_HANDLE )
    {
        VRHI_ERR( "vhCreateSwapchain(): Failed to create surface\n" );
        return VRHI_INVALID_SWAPCHAIN;
    }

    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR( g_vulkanPhysicalDevice, g_QueueFamilyGraphics, sc.surface, &supported );
    if ( !supported )
    {
        vkDestroySurfaceKHR( g_vulkanInstance, sc.surface, nullptr );
        VRHI_ERR( "vhCreateSwapchain(): Graphics queue family does not support this surface\n" );
        return VRHI_INVALID_SWAPCHAIN;
    }

    if ( width <= 0 || height <= 0 )
    {
        sc.isMinimized = true;
        sc.windowSize = glm::uvec2( 0, 0 );
        g_vhSwapchains[id] = std::move( sc );
        return id;
    }

    if ( !vhSwapchainCreate_Internal( sc, sc.hdrMode, width, height ) )
    {
        vkDestroySurfaceKHR( g_vulkanInstance, sc.surface, nullptr );
        return VRHI_INVALID_SWAPCHAIN;
    }
    sc.currentSwapchainIndex = 0;
    sc.acquireSemaphoreIndex = 0;

    vkAcquireNextImageKHR( g_vulkanDevice, sc.swapchain, UINT64_MAX,
        sc.acquireSemaphores[sc.acquireSemaphoreIndex], VK_NULL_HANDLE, &sc.currentSwapchainIndex );

    g_vhSwapchains[id] = std::move( sc );
    return id;
}

void vhDestroySwapchain( vhSwapchainID swapchain )
{
    if ( swapchain == VRHI_INVALID_SWAPCHAIN || swapchain == g_vhPrimarySwapchain )
        return;
    auto it = g_vhSwapchains.find( swapchain );
    if ( it == g_vhSwapchains.end() ) return;
    vhFinish();
    vhBindingSetCacheClear();
    vhFBOCacheReset();
    for ( int i = 0; i < VRHI_MAX_FRAMES_INFLIGHT; ++i ) g_vhDevice->runGarbageCollection();
    vhSwapchainDestroy_Internal( it->second );
    g_vhSwapchains.erase( it );
}

vhTexture vhGetSwapchainBackbuffer( vhSwapchainID swapchain )
{
    auto it = g_vhSwapchains.find( swapchain );
    if ( it == g_vhSwapchains.end() ) return VRHI_INVALID_HANDLE;
    vhSwapchain& sc = it->second;
    if ( sc.isMinimized ) return VRHI_INVALID_HANDLE;
    if ( sc.isHeadless ) return sc.headlessBackbuffer;
    if ( sc.swapchain == VK_NULL_HANDLE && !sc.metalDrawable ) return VRHI_INVALID_HANDLE;
    if ( sc.textures.empty() ) return VRHI_INVALID_HANDLE;
    return sc.textures[sc.currentSwapchainIndex];
}

bool vhPresentSwapchain( vhSwapchainID swapchain )
{
    auto it = g_vhSwapchains.find( swapchain );
    if ( it == g_vhSwapchains.end() ) return false;
    // Drain backend so the main thread can use the same nvrhi command list for swapchain semaphore ops below.
    vhFlush( true );
    uint64_t instance;
    return vhSwapchainPresentAndAcquire_Internal( it->second, instance );
}

void vhResizeSwapchain( vhSwapchainID swapchain, int width, int height )
{
    auto it = g_vhSwapchains.find( swapchain );
    if ( it == g_vhSwapchains.end() ) return;
    vhSwapchain& sc = it->second;

    if ( width <= 0 || height <= 0 )
    {
        sc.isMinimized = true;
        sc.windowSize = glm::uvec2( 0, 0 );
        return;
    }
    sc.isMinimized = false;

    if ( sc.windowSize.x == ( uint32_t ) width && sc.windowSize.y == ( uint32_t ) height )
        return;

    if ( sc.isHeadless )
    {
        vhSwapchainResizeHeadless_Internal( sc, width, height );
        return;
    }

    vhFinish();
    if ( g_vhInit.useMetal )
    {
        vhSwapchainCreateMetal_Internal( sc, sc.hdrMode, width, height );
        return;
    }

    if ( !vhSwapchainCreate_Internal( sc, sc.hdrMode, width, height ) )
    {
        sc.isMinimized = true;
        sc.windowSize = glm::uvec2( 0, 0 );
        return;
    }
    sc.currentSwapchainIndex = 0;
    sc.acquireSemaphoreIndex = 0;
    vkAcquireNextImageKHR( g_vulkanDevice, sc.swapchain, UINT64_MAX,
        sc.acquireSemaphores[sc.acquireSemaphoreIndex], VK_NULL_HANDLE, &sc.currentSwapchainIndex );
}

glm::uvec2 vhGetSwapchainSize( vhSwapchainID swapchain )
{
    auto it = g_vhSwapchains.find( swapchain );
    if ( it == g_vhSwapchains.end() ) return glm::uvec2( 0, 0 );
    return it->second.windowSize;
}

// -------------------------------------------------------- Dummy Resources --------------------------------------------------------

static nvrhi::BufferHandle s_vhDummyOmniBuffer = nullptr;
static nvrhi::SamplerHandle s_vhDummySampler = nullptr;
static nvrhi::TextureHandle s_vhDummyTextures[10][3] = { 0 }; // [Dim][Float/UInt/SInt] - 10 texture dimensions

void vhInitDummyResources()
{
    // Ensure we have a device
    if ( !g_vhDevice ) return;

    // Check if already initialised
    if ( s_vhDummyOmniBuffer ) return;

    VRHI_LOG( "    Initialising dummy resources...\n" );

    nvrhi::CommandListHandle cl = g_vhDevice->createCommandList();
    cl->open();

    // Create The Omni-Buffer
    nvrhi::BufferDesc bDesc;
    bDesc.byteSize = 4096;
    bDesc.structStride = 4;
    bDesc.debugName = "DummyOmniBuffer";
    bDesc.isConstantBuffer = true;
    bDesc.isVolatile = false;
    bDesc.canHaveUAVs = true;
    bDesc.canHaveTypedViews = true;
    bDesc.canHaveRawViews = true;
    bDesc.format = nvrhi::Format::R32_FLOAT;
    bDesc.initialState = nvrhi::ResourceStates::Common;
    bDesc.keepInitialState = true;

    s_vhDummyOmniBuffer = g_vhDevice->createBuffer( bDesc );
    cl->clearBufferUInt( s_vhDummyOmniBuffer, 0 );

    // Create Texture Permutations
    std::vector< nvrhi::TextureDimension > dims =
    {
        nvrhi::TextureDimension::Texture2D,
        nvrhi::TextureDimension::Texture2DArray,
        nvrhi::TextureDimension::Texture3D,
        nvrhi::TextureDimension::TextureCube,
        nvrhi::TextureDimension::TextureCubeArray
    };

    for ( auto dim : dims )
    {
        for ( int i = 0; i < 3; ++i )
        {
            nvrhi::TextureDesc tDesc;
            tDesc.dimension = dim;
            tDesc.width = 1;
            tDesc.height = 1;
            tDesc.depth = ( dim == nvrhi::TextureDimension::Texture3D ) ? 1 : 1;
            tDesc.arraySize = ( dim == nvrhi::TextureDimension::TextureCube || dim == nvrhi::TextureDimension::TextureCubeArray ) ? 6 : 1;
            tDesc.mipLevels = 1;
            tDesc.isShaderResource = true;
            tDesc.isUAV = true;
            tDesc.enableAutomaticStateTracking( nvrhi::ResourceStates::ShaderResource );
            tDesc.debugName = "DummyTexture";

            if ( i == 0 ) tDesc.format = nvrhi::Format::RGBA8_UNORM;      // Float
            else if ( i == 1 ) tDesc.format = nvrhi::Format::R8_UINT;     // UInt
            else if ( i == 2 ) tDesc.format = nvrhi::Format::R8_SINT;     // SInt

            nvrhi::TextureHandle handle = g_vhDevice->createTexture( tDesc );
            s_vhDummyTextures[( int ) dim][i] = handle;

            if ( i == 0 )
            {
                nvrhi::Color clearColour( 0.f );
                cl->clearTextureFloat( handle, nvrhi::AllSubresources, clearColour );
            }
            else
            {
                cl->clearTextureUInt( handle, nvrhi::AllSubresources, 0 );
            }
        }
    }

    // Create Sampler
    nvrhi::SamplerDesc sDesc;
    sDesc.addressU = sDesc.addressV = sDesc.addressW = nvrhi::SamplerAddressMode::Clamp;
    s_vhDummySampler = g_vhDevice->createSampler( sDesc );

    cl->close();
    if ( g_vhDevice->executeCommandList( cl ) != 0 )
        g_vhCmdQueueSubmitted[( uint64_t ) nvrhi::CommandQueue::Graphics] = true;
}

void vhShutdownDummyResources()
{
    s_vhDummyOmniBuffer = nullptr;
    s_vhDummySampler = nullptr;
    for ( int i = 0; i < 10; ++i )
    {
        for ( int j = 0; j < 3; ++j )
        {
            s_vhDummyTextures[i][j] = nullptr;
        }
    }
}

nvrhi::BindingSetItem vhGetDummyBindingItem( const nvrhi::BindingLayoutItem& layoutItem, nvrhi::Format expectedFormat, nvrhi::TextureDimension expectedDim )
{
    using namespace nvrhi;

    // Buffer Fallback (OmniBuffer covers all)
    if ( layoutItem.type == ResourceType::ConstantBuffer || layoutItem.type == ResourceType::VolatileConstantBuffer )
        return BindingSetItem::ConstantBuffer( layoutItem.slot, s_vhDummyOmniBuffer );

    if ( layoutItem.type == ResourceType::StructuredBuffer_SRV )
        return BindingSetItem::StructuredBuffer_SRV( layoutItem.slot, s_vhDummyOmniBuffer );
    if ( layoutItem.type == ResourceType::StructuredBuffer_UAV )
        return BindingSetItem::StructuredBuffer_UAV( layoutItem.slot, s_vhDummyOmniBuffer );
    if ( layoutItem.type == ResourceType::RawBuffer_SRV )
        return BindingSetItem::RawBuffer_SRV( layoutItem.slot, s_vhDummyOmniBuffer );
    if ( layoutItem.type == ResourceType::RawBuffer_UAV )
        return BindingSetItem::RawBuffer_UAV( layoutItem.slot, s_vhDummyOmniBuffer );

    // Use expectedFormat so the View is created with the correct Type
    if ( layoutItem.type == ResourceType::TypedBuffer_SRV )
        return BindingSetItem::TypedBuffer_SRV( layoutItem.slot, s_vhDummyOmniBuffer, expectedFormat );
    if ( layoutItem.type == ResourceType::TypedBuffer_UAV )
        return BindingSetItem::TypedBuffer_UAV( layoutItem.slot, s_vhDummyOmniBuffer, expectedFormat );

    // Sampler Fallback
    if ( layoutItem.type == ResourceType::Sampler )
        return BindingSetItem::Sampler( layoutItem.slot, s_vhDummySampler );

    if ( layoutItem.type == ResourceType::RayTracingAccelStruct )
        return BindingSetItem::None( layoutItem.slot );

    // Texture Fallback
    if ( layoutItem.type == ResourceType::Texture_SRV || layoutItem.type == ResourceType::Texture_UAV )
    {
        // Determine Format Mode
        int mode = 0; // Float
        const auto& fmtInfo = getFormatInfo( expectedFormat );
        // UNKNOWN carries no scalar type; retain the float fallback rather than infer UInt.
        if ( fmtInfo.kind == FormatKind::Integer && expectedFormat != Format::UNKNOWN )
        {
            mode = fmtInfo.isSigned ? 2 : 1; // SInt : UInt
        }

        // Look up the texture
        if ( expectedDim == TextureDimension::Unknown ) expectedDim = TextureDimension::Texture2D;
        nvrhi::TextureHandle tex = s_vhDummyTextures[( int ) expectedDim][mode];
        if ( !tex ) tex = s_vhDummyTextures[( int ) TextureDimension::Texture2D][mode]; // Fallback

        if ( layoutItem.type == ResourceType::Texture_SRV )
            return BindingSetItem::Texture_SRV( layoutItem.slot, tex, expectedFormat );
        else
            return BindingSetItem::Texture_UAV( layoutItem.slot, tex, expectedFormat );
    }

    return BindingSetItem::None( layoutItem.slot );
}

// -------------------------------------------------------- PSO Cache --------------------------------------------------------

// Make komihash work faster in debug mode.
#if defined(_MSC_VER)
#pragma runtime_checks("", off)
#endif // #if defined(_MSC_VER)

uint64_t vhHashBindingLayout( const nvrhi::BindingLayoutDesc& desc )
{
    // static_assert( sizeof( nvrhi::BindingLayoutDesc ) == 64, "nvrhi::BindingLayoutDesc size mismatch" );
    static_assert( sizeof( nvrhi::BindingLayoutItem ) == 8, "nvrhi::BindingLayoutItem size mismatch" );

    uint64_t h = 0;
    h = komihash( &desc.visibility,                  sizeof( desc.visibility ),                  h );
    h = komihash( &desc.registerSpace,               sizeof( desc.registerSpace ),               h );
    h = komihash( &desc.registerSpaceIsDescriptorSet, sizeof( desc.registerSpaceIsDescriptorSet ), h );
    h = komihash( &desc.bindingOffsets,               sizeof( desc.bindingOffsets ),               h );

    // Bulk-hash all binding items in one call. BindingLayoutItem is an 8-byte POD with no
    // pointer members, so the whole array is safe to treat as a flat byte span.
    if ( !desc.bindings.empty() )
        h = komihash( desc.bindings.data(), desc.bindings.size() * sizeof( nvrhi::BindingLayoutItem ), h );

    return h;
}

uint64_t vhHashShaderDebugName( nvrhi::ShaderHandle shader )
{
    if ( !shader ) return 0;
    const std::string& debugName = shader->getDesc().debugName;
    if ( !debugName.empty() )
    {
        return komihash( debugName.data(), debugName.size(), 0 );
    }
    return 0;
}

uint64_t vhHashShaderSPIRV( const std::vector< uint32_t >& spirv )
{
    auto sz = spirv.size();
    uint64_t h = 0;
    h = komihash( &sz, sizeof( sz ), h );
    h = komihash( spirv.data(), sz * sizeof( uint32_t ), h );
    return h;
}

uint64_t vhHashInputLayout( nvrhi::InputLayoutHandle layout )
{
    // static_assert( sizeof( nvrhi::VertexAttributeDesc ) == 64, "nvrhi::VertexAttributeDesc size mismatch" );
    if ( !layout ) return 0;
    uint64_t h = 0;
    uint32_t count = layout->getNumAttributes();

    for ( uint32_t i = 0; i < count; ++i )
    {
        const nvrhi::VertexAttributeDesc* attr = layout->getAttributeDesc( i );
        if ( attr )
        {
            h = komihash( attr->name.data(), attr->name.size(), h );
            h = komihash( &attr->format, sizeof( attr->format ), h );
            h = komihash( &attr->arraySize, sizeof( attr->arraySize ), h );
            h = komihash( &attr->bufferIndex, sizeof( attr->bufferIndex ), h );
            h = komihash( &attr->offset, sizeof( attr->offset ), h );
            h = komihash( &attr->elementStride, sizeof( attr->elementStride ), h );
            h = komihash( &attr->isInstanced, sizeof( attr->isInstanced ), h );
        }
    }
    return h;
}

uint64_t vhHashVertexAttributeDesc( int location, const nvrhi::VertexAttributeDesc& attr, uint64_t h )
{
    h = komihash( &location,           sizeof( location ),           h );
    h = komihash( &attr.format,        sizeof( attr.format ),        h );
    h = komihash( &attr.arraySize,     sizeof( attr.arraySize ),     h );
    h = komihash( &attr.bufferIndex,   sizeof( attr.bufferIndex ),   h );
    h = komihash( &attr.offset,        sizeof( attr.offset ),        h );
    h = komihash( &attr.elementStride, sizeof( attr.elementStride ), h );
    h = komihash( &attr.isInstanced,   sizeof( attr.isInstanced ),   h );
    return h;
}

static uint64_t vhHashRenderState( const nvrhi::RenderState& rs )
{
    static_assert( sizeof( nvrhi::RenderState ) == 144, "nvrhi::RenderState size mismatch" );

    uint64_t h = 0;
    h = komihash( &rs.blendState, sizeof( rs.blendState ), h );
    h = komihash( &rs.depthStencilState, sizeof( rs.depthStencilState ), h );
    h = komihash( &rs.rasterState, sizeof( rs.rasterState ), h );
    h = komihash( &rs.singlePassStereo, sizeof( rs.singlePassStereo ), h );
    return h;
}

static uint64_t vhHashFramebufferInfo( const nvrhi::FramebufferInfo& fb )
{
    static_assert( sizeof( nvrhi::FramebufferInfo ) == 32, "nvrhi::FramebufferInfo size mismatch" );
    uint64_t h = 0;
    for ( auto fmt : fb.colorFormats ) h = komihash( &fmt, sizeof( fmt ), h );
    h = komihash( &fb.depthFormat, sizeof( fb.depthFormat ), h );
    h = komihash( &fb.sampleCount, sizeof( fb.sampleCount ), h );
    h = komihash( &fb.sampleQuality, sizeof( fb.sampleQuality ), h );
    return h;
}

uint64_t vhHashGraphicsPipeline( const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& fbInfo )
{
    static_assert( sizeof( nvrhi::GraphicsPipelineDesc ) == 280, "nvrhi::GraphicsPipelineDesc size mismatch" );
    uint64_t h = 0;

    // Core State

    h = komihash( &desc.primType, sizeof( desc.primType ), h );
    h = komihash( &desc.patchControlPoints, sizeof( desc.patchControlPoints ), h );

    // Input Layout

    uint64_t hInput = vhHashInputLayout( desc.inputLayout );
    h = komihash( &hInput, sizeof( hInput ), h );

    // Shaders

    uint64_t hVS = vhHashShaderDebugName( desc.VS ); h = komihash( &hVS, sizeof( hVS ), h );
    uint64_t hHS = vhHashShaderDebugName( desc.HS ); h = komihash( &hHS, sizeof( hHS ), h );
    uint64_t hDS = vhHashShaderDebugName( desc.DS ); h = komihash( &hDS, sizeof( hDS ), h );
    uint64_t hGS = vhHashShaderDebugName( desc.GS ); h = komihash( &hGS, sizeof( hGS ), h );
    uint64_t hPS = vhHashShaderDebugName( desc.PS ); h = komihash( &hPS, sizeof( hPS ), h );

    // Render State

    uint64_t hRS = vhHashRenderState( desc.renderState );
    h = komihash( &hRS, sizeof( hRS ), h );

    // Variable Rate Shading

    h = komihash( &desc.shadingRateState.enabled, sizeof( desc.shadingRateState.enabled ), h );
    h = komihash( &desc.shadingRateState.shadingRate, sizeof( desc.shadingRateState.shadingRate ), h );
    h = komihash( &desc.shadingRateState.pipelinePrimitiveCombiner, sizeof( desc.shadingRateState.pipelinePrimitiveCombiner ), h );
    h = komihash( &desc.shadingRateState.imageCombiner, sizeof( desc.shadingRateState.imageCombiner ), h );

    // Binding Layouts

    for ( const auto& layoutHandle : desc.bindingLayouts )
    {
        const nvrhi::BindingLayoutDesc* layoutDesc = layoutHandle->getDesc();
        if ( layoutDesc )
        {
            uint64_t hLayout = vhHashBindingLayout( *layoutDesc );
            h = komihash( &hLayout, sizeof( hLayout ), h );
        }
        else
        {
            auto layout = layoutHandle.Get();
            h = komihash( &layout, sizeof( layout ), h );
        }
    }

    // Framebuffer Compatibility

    uint64_t hFB = vhHashFramebufferInfo( fbInfo );
    h = komihash( &hFB, sizeof( hFB ), h );

    return h;
}

#if defined(_MSC_VER)
#pragma runtime_checks("", restore)
#endif

uint64_t vhHashComputePipeline( const nvrhi::ComputePipelineDesc& desc )
{
    static_assert( sizeof( nvrhi::ComputePipelineDesc ) == 80, "nvrhi::ComputePipelineDesc size mismatch" );
    uint64_t h = vhHashShaderDebugName( desc.CS );

    for ( const auto& layoutHandle : desc.bindingLayouts )
    {
        assert( layoutHandle );
        const nvrhi::BindingLayoutDesc* layoutDesc = layoutHandle->getDesc();
        if ( layoutDesc )
        {
            uint64_t hLayout = vhHashBindingLayout( *layoutDesc );
            h = komihash( &hLayout, sizeof( hLayout ), h );
        }
        else
        {
            auto layout = layoutHandle.Get();
            h = komihash( &layout, sizeof( layout ), h );
        }
    }

    return h;
}

static std::unordered_map< uint64_t, nvrhi::ComputePipelineHandle > s_PSOCache_Compute;
static std::unordered_map< uint64_t, nvrhi::GraphicsPipelineHandle > s_PSOCache_Graphics;

void vhPSOCacheShutdown()
{
    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    s_PSOCache_Compute.clear();
    s_PSOCache_Graphics.clear();
}

nvrhi::ComputePipelineHandle vhPSOCacheGet( const nvrhi::ComputePipelineDesc& desc )
{
    uint64_t hash = vhHashComputePipeline( desc );

    auto it = s_PSOCache_Compute.find( hash );
    if ( it != s_PSOCache_Compute.end() )
    {
        if ( g_vhInit.logPSOCache ) VRHI_LOG( "vhPSOCacheGet() : Compute PSO hash 0x%llx found in cache.\n", hash );
        return it->second;
    }
    if ( g_vhInit.logPSOCache ) VRHI_LOG( "vhPSOCacheGet() : Compute PSO hash 0x%llx cache missing. Compiling.\n", hash );

    nvrhi::ComputePipelineHandle pso = nullptr;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        pso = g_vhDevice->createComputePipeline( desc );
        s_PSOCache_Compute[hash] = pso;
        g_vhPSOCompileCounter++;
    }
    return pso;
}

nvrhi::GraphicsPipelineHandle vhPSOCacheGet( const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& fbInfo )
{
    uint64_t hash = vhHashGraphicsPipeline( desc, fbInfo );

    auto it = s_PSOCache_Graphics.find( hash );
    if ( it != s_PSOCache_Graphics.end() )
    {
        if ( g_vhInit.logPSOCache ) VRHI_LOG( "vhPSOCacheGet() : Graphics PSO hash 0x%llx found in cache.\n", hash );
        return it->second;
    }
    if ( g_vhInit.logPSOCache ) VRHI_LOG( "vhPSOCacheGet() : Graphics PSO hash 0x%llx cache missing. Compiling.\n", hash );

    nvrhi::GraphicsPipelineHandle pso = nullptr;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        pso = g_vhDevice->createGraphicsPipeline( desc, fbInfo );
        s_PSOCache_Graphics[hash] = pso;
        g_vhPSOCompileCounter++;
    }
    return pso;
}

uint64_t vhHashBindingSet( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout )
{
    static_assert( sizeof( nvrhi::BindingSetItem ) == 40, "nvrhi::BindingSetItem size mismatch" );

    // We expect desc to be zero init.
    void* pLayout = layout;
    uint64_t h = komihash( &pLayout, sizeof( pLayout ), 0 );
    h = komihash( &desc.trackLiveness, sizeof( desc.trackLiveness ), h );

    if ( !desc.bindings.empty() )
    {
        constexpr size_t kStackMax = 16;
        nvrhi::BindingSetItem stackBuf[kStackMax];
        std::vector< nvrhi::BindingSetItem > heapBuf;

        nvrhi::BindingSetItem* canonical = stackBuf;
        const size_t count = desc.bindings.size();
        if ( count > kStackMax )
        {
            heapBuf.resize( count );
            canonical = heapBuf.data();
        }

        for ( size_t i = 0; i < count; ++i )
        {
            canonical[i] = desc.bindings[i];

            // Deterministic hash requires deterministic padding.
            assert( canonical[i].unused == 0 );
            assert( canonical[i].unused2 == 0 );

            // For null handles, view parameters are meaningless — zero them so
            // they don't pollute the hash.
            if ( !canonical[i].resourceHandle )
            {
                canonical[i].format = nvrhi::Format::UNKNOWN;
                canonical[i].dimension = nvrhi::TextureDimension::Unknown;
                canonical[i].rawData[0] = 0;
                canonical[i].rawData[1] = 0;
            }
        }

        h = komihash( canonical, count * sizeof( nvrhi::BindingSetItem ), h );
    }

    return h;
}

static std::unordered_map< uint64_t, nvrhi::BindingSetHandle > s_bindingSetCache;
static constexpr size_t kMaxCachedBindingSets = 4096;
static size_t s_bindingSetCacheEvictBucket = 0;

void vhBindingSetCacheClear_DeviceStateLocked()
{
    s_bindingSetCache.clear();
    s_bindingSetCacheEvictBucket = 0;
}

void vhBindingSetCacheClear()
{
    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    vhBindingSetCacheClear_DeviceStateLocked();
}

nvrhi::BindingSetHandle vhGetBindingSet( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout )
{
    uint64_t hash = vhHashBindingSet( desc, layout );

    auto it = s_bindingSetCache.find( hash );
    if ( it != s_bindingSetCache.end() )
        return it->second;

    nvrhi::BindingSetHandle bset = nullptr;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        if ( s_bindingSetCache.size() >= kMaxCachedBindingSets )
        {
            const size_t bucketCount = s_bindingSetCache.bucket_count();
            size_t bucket = s_bindingSetCacheEvictBucket;
            while ( s_bindingSetCache.begin( bucket ) == s_bindingSetCache.end( bucket ) )
                bucket = ( bucket + 1 ) % bucketCount;
            const uint64_t evictHash = s_bindingSetCache.begin( bucket )->first;
            s_bindingSetCache.erase( evictHash );
            s_bindingSetCacheEvictBucket = ( bucket + 1 ) % bucketCount;
        }
        bset = g_vhDevice->createBindingSet( desc, layout );
        s_bindingSetCache[hash] = bset;
    }
    return bset;
}

uint64_t vhHashSamplerDesc( const nvrhi::SamplerDesc& desc )
{
    static_assert( offsetof( nvrhi::SamplerDesc, borderColor ) == 0
        && offsetof( nvrhi::SamplerDesc, maxAnisotropy ) == 16
        && offsetof( nvrhi::SamplerDesc, mipBias ) == 20
        && offsetof( nvrhi::SamplerDesc, minFilter ) == 24
        && offsetof( nvrhi::SamplerDesc, magFilter ) == 25
        && offsetof( nvrhi::SamplerDesc, mipFilter ) == 26
        && offsetof( nvrhi::SamplerDesc, addressU ) == 27
        && offsetof( nvrhi::SamplerDesc, addressV ) == 28
        && offsetof( nvrhi::SamplerDesc, addressW ) == 29
        && offsetof( nvrhi::SamplerDesc, reductionType ) == 30
        && offsetof( nvrhi::SamplerDesc, compareFunc ) == 31
        && sizeof( nvrhi::SamplerDesc ) == 32, "nvrhi::SamplerDesc layout mismatch" );
    return komihash( &desc, sizeof( desc ), 0 );
}

uint64_t vhHashGlobalUniform( const vhGlobalUniform& u )
{
    return komihash( &u, sizeof( u ), 0 );
}

uint64_t vhHashWorldUniform( const vhWorldUniform& u )
{
    return komihash( &u, sizeof( u ), 0 );
}

uint64_t vhHashReflectionMembers( const std::vector< vhReflectionMember >& members )
{
    uint64_t h = 0;

    size_t count = members.size();
    h = komihash( &count, sizeof( count ), h );

    for ( const auto& member : members )
    {
        if ( !member.name.empty() )
        {
            h = komihash( member.name.data(), member.name.size(), h );
        }
        else
        {
            uint32_t marker = 0xdeadbeef;
            h = komihash( &marker, sizeof( marker ), h );
        }
        h = komihash( &member.offset, sizeof( member.offset ), h );
        h = komihash( &member.size, sizeof( member.size ), h );
    }

    return h;
}

uint64_t vhHashFrameBuffer( const nvrhi::FramebufferDesc& desc )
{
    uint64_t h = 0;
    for ( const auto& at : desc.colorAttachments )
    {
        h = komihash( &at.texture, sizeof( at.texture ), h );
        h = komihash( &at.subresources, sizeof( at.subresources ), h );
        h = komihash( &at.format, sizeof( at.format ), h );
        h = komihash( &at.isReadOnly, sizeof( at.isReadOnly ), h );
    }
    h = komihash( &desc.depthAttachment.texture, sizeof( desc.depthAttachment.texture ), h );
    h = komihash( &desc.depthAttachment.subresources, sizeof( desc.depthAttachment.subresources ), h );
    h = komihash( &desc.depthAttachment.format, sizeof( desc.depthAttachment.format ), h );
    h = komihash( &desc.depthAttachment.isReadOnly, sizeof( desc.depthAttachment.isReadOnly ), h );
    
    // Also hash shading rate if needed, though not explicitly requested, good practice to match struct
    h = komihash( &desc.shadingRateAttachment.texture, sizeof( desc.shadingRateAttachment.texture ), h );
    
    return h;
}

static std::unordered_map< uint64_t, nvrhi::FramebufferHandle > s_FBOCache;

void vhFBOCacheInvalidateTexture( nvrhi::ITexture* texture )
{
    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    std::erase_if( s_FBOCache, [texture]( const auto& entry )
    {
        const auto& desc = entry.second->getDesc();
        if ( desc.depthAttachment.texture == texture || desc.shadingRateAttachment.texture == texture ) return true;
        for ( const auto& attachment : desc.colorAttachments )
        {
            if ( attachment.texture == texture ) return true;
        }
        return false;
    } );
}

void vhFBOCacheReset()
{
    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    s_FBOCache.clear();
}

nvrhi::FramebufferHandle vhFBOCacheGet( const nvrhi::FramebufferDesc& desc )
{
    uint64_t hash = vhHashFrameBuffer( desc );
    
    std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
    auto it = s_FBOCache.find( hash );
    if ( it != s_FBOCache.end() )
        return it->second;
        
    nvrhi::FramebufferHandle fb = g_vhDevice->createFramebuffer( desc );
    if ( fb ) s_FBOCache[hash] = fb;
    return fb;
}

void vhDrawCommonInternal(
    vhStateId state,
    uint32_t flags,
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t startVertexLocation,
    uint32_t startIndexLocation,
    uint32_t startInstanceLocation,
    uint32_t drawCount
)
{
    VIDL_vhDrawCommonInternal* cmd = vhCmdAlloc<VIDL_vhDrawCommonInternal>( state, flags, vertexCount, instanceCount, startVertexLocation, startIndexLocation, startInstanceLocation, drawCount );
    vhCmdEnqueue( cmd );
}
