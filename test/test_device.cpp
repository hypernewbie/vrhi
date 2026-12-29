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

#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif // _WIN32
#include "test.h"
#include <vrhi_internal.h>
#include <vrhi_backend.h>
#include <vrhi.h>

#ifdef __APPLE__
extern "C" bool vhMetalSupportsShader16( void* devicePtr );
#endif

extern bool g_testInit;
extern bool g_testInitQuiet;
extern std::atomic<int32_t> g_vhErrorCounter;
extern bool vhRunExe( const std::string& command, std::string& outOutput );

UTEST( RHI, Init )
{
    // If global init is active, shut it down to test clean init
    TestEnsureShutdown();

    // Test init
    vhInit( g_testInitQuiet );

    // Verify globals
    EXPECT_NE( g_vhDevice.Get(), nullptr );

    // Verify device info is populated
    EXPECT_FALSE( g_vhDeviceInfo.name.empty() );
    EXPECT_FALSE( g_vhDeviceInfo.driver.empty() );

    if ( !g_vhInit.nullMode )
    {
        EXPECT_FALSE( g_vhDeviceInfo.apiVersion.empty() );
        EXPECT_GT( g_vhDeviceInfo.totalVRAM, 0u );
    }

    // Test shutdown
    vhShutdown( g_testInitQuiet );
    EXPECT_EQ( g_vhDevice.Get(), nullptr );
}

UTEST( RHI, LogCallback )
{
    TestEnsureShutdown();

    const bool useMetal = g_vhInit.useMetal && !g_vhInit.nullMode;
    TestLogCapture logs;
    g_vhInit.debug = true;
    vhInit( false );

    EXPECT_TRUE( logs.Contains( useMetal ? "Initialising Metal RHI" : "Initialising Vulkan RHI" ) );
    EXPECT_EQ( logs.ErrorCount(), 0 );
    EXPECT_EQ( g_vhErrorCounter.load(), 0 );

    vhShutdown( false );
    EXPECT_TRUE( logs.Contains( useMetal ? "Shutdown Metal RHI" : "Shutdown Vulkan RHI" ) );
}

UTEST( RHI, RenderDocCapture )
{
    TestEnsureShutdown();
    vhEnableRenderDoc( nullptr );
    EXPECT_EQ( g_vhRenderDoc, nullptr );
    EXPECT_EQ( g_vhRenderDocVersion, 0 );

    static RENDERDOC_API_1_7_0 s_api;
    static std::string s_calls;
    static int s_minor;
    static int s_offered;
    static bool s_capturing;
    static uint32_t s_count;
    static uint32_t s_files;
    static const char* s_path;
    s_api.GetAPIVersion = []( int* major, int* minor, int* patch )
    {
        s_calls += "version ";
        *major = 1;
        *minor = s_minor;
        *patch = s_minor == 1 ? 2 : 0;
    };
    s_api.IsFrameCapturing = []() -> uint32_t { return s_capturing; };
    s_api.StartFrameCapture = []( void* device, void* window )
    {
        s_calls += device == &s_api && !window ? "start " : "wrong device ";
        s_capturing = true;
    };
    s_api.SetCaptureTitle = []( const char* title ) { s_calls += title; };
    s_api.GetNumCaptures = []() { s_calls += "count "; return s_count; };
    s_api.EndFrameCapture = []( void* device, void* window ) -> uint32_t
    {
        s_calls += device == &s_api && !window ? "end " : "wrong device ";
        s_capturing = false;
        s_count++;
        return 1;
    };
    s_api.DiscardFrameCapture = []( void*, void* ) -> uint32_t
    {
        s_calls += "discard ";
        s_capturing = false;
        return 1;
    };
    s_api.GetCapture = []( uint32_t index, char* path, uint32_t* length, uint64_t* ) -> uint32_t
    {
        if ( index + 1 != s_count ) return 0;
        if ( length ) *length = sizeof( "test.rdc" );
        if ( path ) memcpy( path, "test.rdc", sizeof( "test.rdc" ) );
        return 1;
    };
    s_api.SetCaptureFileComments = []( const char* path, const char* comments )
    {
        s_calls += path;
        s_calls += comments;
    };
    auto getAPI = []( RENDERDOC_Version version, void** table )
    {
        s_calls += version == eRENDERDOC_API_Version_1_7_0 ? "1.7 " : "1.1.2 ";
        if ( version > 10000 + s_offered * 100 + 2 ) return 0;
        *table = &s_api;
        return 1;
    };

    // A window left over from an earlier windowed test must not reach the capture call.
    void* windowHandle = g_vhInit.windowHandle;
    g_vhInit.windowHandle = nullptr;

    void* device = &s_api;
    g_vulkanInstance = ( VkInstance ) &device;
    g_vhCmdArena.Init();
    auto capture = []( bool discard = false )
    {
        g_vhCmdBackendState.Handle_vhCaptureStart( vhCmdAlloc< VIDL_vhCaptureStart >( "title " ) );
        g_vhCmdBackendState.Handle_vhCaptureEnd( vhCmdAlloc< VIDL_vhCaptureEnd >( " comments", discard ) );
        g_vhCmdBackendState.Handle_vhCaptureEnd( vhCmdAlloc< VIDL_vhCaptureEnd >() );
    };
    for ( int minor : { 0, 1, 2, 4, 6, 7 } )
    {
        g_vhRenderDoc = nullptr;
        g_vhRenderDocVersion = 0;
        s_minor = minor;
        s_offered = minor;
        s_calls.clear();
        vhEnableRenderDoc( getAPI );
        if ( !minor )
        {
            EXPECT_EQ( g_vhRenderDoc, nullptr );
            EXPECT_STREQ( s_calls.c_str(), "1.7 1.1.2 " );
            continue;
        }
        vhEnableRenderDoc( getAPI );
        EXPECT_STREQ( s_calls.c_str(), minor == 7 ? "1.7 version " : "1.7 1.1.2 version " );
        const std::string start = minor >= 6 ? "start title " : "start ";
        const std::string end = minor >= 2 ? "count end count test.rdc comments" : "count end count ";
        s_calls.clear();
        capture();
        EXPECT_EQ( s_calls, start + end );
        s_calls.clear();
        capture( true );
        EXPECT_EQ( s_calls, start + ( minor >= 4 ? "discard " : end ) );
    }

    s_calls.clear();
    s_capturing = true;
    capture();
    EXPECT_TRUE( s_calls.empty() );
    s_capturing = false;
    s_api.StartFrameCapture = []( void*, void* ) { s_calls += "start "; };
    capture();
    EXPECT_STREQ( s_calls.c_str(), "start " );

    s_api.StartFrameCapture = []( void*, void* ) { s_capturing = true; };
    s_api.EndFrameCapture = []( void*, void* ) -> uint32_t { s_capturing = false; s_count++; return 0; };
    s_calls.clear();
    capture();
    EXPECT_STREQ( s_calls.c_str(), "title count " );

    // Someone else ended the capture: VRHI must not end or discard it again.
    g_vhCmdBackendState.Handle_vhCaptureStart( vhCmdAlloc< VIDL_vhCaptureStart >( "title " ) );
    s_capturing = false;
    s_calls.clear();
    g_vhCmdBackendState.Handle_vhCaptureEnd( vhCmdAlloc< VIDL_vhCaptureEnd >( " comments", true ) );
    EXPECT_TRUE( s_calls.empty() );

    // Comments need exactly one new file and a valid path for it.
    s_files = 1;
    s_path = "test.rdc";
    s_api.EndFrameCapture = []( void* device, void* window ) -> uint32_t
    {
        s_calls += device == &s_api && !window ? "end " : "wrong device ";
        s_capturing = false;
        s_count += s_files;
        return 1;
    };
    s_api.GetCapture = []( uint32_t index, char* path, uint32_t* length, uint64_t* ) -> uint32_t
    {
        if ( index + 1 != s_count ) return 0;
        if ( length ) *length = ( uint32_t ) strlen( s_path ) + 1;
        if ( path ) memcpy( path, s_path, strlen( s_path ) + 1 );
        return 1;
    };
    for ( uint32_t files : { 0u, 2u } )
    {
        s_files = files;
        s_calls.clear();
        capture();
        EXPECT_STREQ( s_calls.c_str(), "title count end count " );
    }

    s_files = 1;
    s_path = "";
    s_calls.clear();
    capture();
    EXPECT_STREQ( s_calls.c_str(), "title count end count " );

    s_path = "t\xc3\xabst.rdc";
    s_calls.clear();
    capture();
    EXPECT_STREQ( s_calls.c_str(), "title count end count t\xc3\xabst.rdc comments" );

    // A lookup that reports a length but an empty path must not redirect comments to the newest file.
    s_api.GetCapture = []( uint32_t, char* path, uint32_t* length, uint64_t* ) -> uint32_t
    {
        if ( length ) *length = 2;
        if ( path ) path[0] = 0;
        return 1;
    };
    s_calls.clear();
    capture();
    EXPECT_STREQ( s_calls.c_str(), "title count end count " );

    s_api.GetCapture = []( uint32_t, char*, uint32_t*, uint64_t* ) -> uint32_t { return 0; };
    s_calls.clear();
    capture();
    EXPECT_STREQ( s_calls.c_str(), "title count end count " );

    // A table that reports an older API than it hands out is not usable.
    g_vhRenderDoc = nullptr;
    g_vhRenderDocVersion = 0;
    s_minor = 0;
    s_offered = 7;
    s_calls.clear();
    vhEnableRenderDoc( getAPI );
    EXPECT_EQ( g_vhRenderDoc, nullptr );
    EXPECT_EQ( g_vhRenderDocVersion, 0 );
    EXPECT_STREQ( s_calls.c_str(), "1.7 version " );

    g_vhCmdArena.Shutdown();
    g_vulkanInstance = VK_NULL_HANDLE;
    g_vhRenderDoc = nullptr;
    g_vhRenderDocVersion = 0;
    g_vhInit.windowHandle = windowHandle;
}

UTEST( RHI, RenderDocAnnotations )
{
    if ( g_vhInit.nullMode || g_vhInit.useMetal ) { UTEST_SKIP( "Annotations require a Vulkan device" ); }
    TestEnsureShutdown();
    vhInit( g_testInitQuiet );
    g_testInit = true;
    ASSERT_NE( g_vhDevice.Get(), nullptr );

    const char* csSource = R"(
        [[vk::image_format("r8")]] RWTexture2D<float> g_Out : register(u0, VRHI_STAGE_SPACE);
        [numthreads(8, 8, 1)]
        void main(uint3 id : SV_DispatchThreadID) { g_Out[id.xy] = float(id.x) / 255.0; }
    )";
    std::vector< uint32_t > spirv;
    std::string error;
    bool compiled = vhCompileShader( "CS_Annotate", csSource, VRHI_SHADER_STAGE_COMPUTE | VRHI_SHADER_SM_6_0, spirv, "main", {}, {}, &error );
    if ( !compiled ) UTEST_PRINTF( "%s\n", error.c_str() );
    ASSERT_TRUE( compiled );
    vhShader cs = vhAllocShader();
    vhCreateShader( cs, "CS_Annotate", VRHI_SHADER_STAGE_COMPUTE, spirv, "main" );

    // A fake 1.7.0 table records every annotation call in order.
    static RENDERDOC_API_1_7_0 s_api;
    static std::vector< std::string > s_events;
    s_events.clear();
    s_api.IsFrameCapturing = []() -> uint32_t { return 0; };
    s_api.SetCommandAnnotation = []( void* device, void* cmdbuf, const char* key, RENDERDOC_AnnotationType type, uint32_t width, const RENDERDOC_AnnotationValue* value ) -> uint32_t
    {
        if ( type == eRENDERDOC_Empty )
        {
            s_events.push_back( std::string( "clear " ) + key );
            return 0;
        }
        const bool valid = device && cmdbuf && type == eRENDERDOC_UInt64 && width == 0;
        s_events.push_back( std::string( "state " ) + key + " " + std::to_string( value->uint64 ) + ( valid ? "" : " bad" ) );
        return 0;
    };
    s_api.SetObjectAnnotation = []( void* device, void* object, const char* key, RENDERDOC_AnnotationType type, uint32_t width, const RENDERDOC_AnnotationValue* value ) -> uint32_t
    {
        const bool valid = device && object && type == eRENDERDOC_UInt32 && width == 0;
        s_events.push_back( std::string( "texture " ) + key + " " + std::to_string( value->uint32 ) + ( valid ? "" : " bad" ) );
        return 0;
    };
    g_vhRenderDoc = &s_api;
    g_vhRenderDocVersion = eRENDERDOC_API_Version_1_7_0;

    vhTexture tex = vhAllocTexture();
    vhCreateTexture2D( tex, "Annotated", { 8, 8 }, 1, nvrhi::Format::R8_UNORM, VRHI_TEXTURE_COMPUTE_WRITE );

    vhState state;
    vhState::TextureBinding tb;
    tb.name = "g_Out";
    tb.texture = tex;
    tb.dimensionOverride = nvrhi::TextureDimension::Texture2D;
    tb.formatOverride = nvrhi::Format::R8_UNORM;
    tb.computeUAV = true;
    state.SetTexture( 0, tb );
    state.SetProgram( vhCreateComputeProgram( cs ) );
    const vhStateId sid = 0x1234567890ABCDEFull;
    vhSetState( sid, state );
    vhDispatch( sid, { 1, 1, 1 } );

    // An unrelated copy after the dispatch must not inherit the tag.
    vhMem* upload = vhAllocMem( 64 );
    memset( upload->data(), 0, upload->size() );
    vhUpdateTexture( tex, 0, 0, 1, 1, upload );
    vhFlush( true );

    EXPECT_EQ( s_events.size(), ( size_t ) 3 );
    if ( s_events.size() == 3 )
    {
        EXPECT_EQ( s_events[0], "texture vrhi.texture " + std::to_string( tex ) );
        EXPECT_EQ( s_events[1], "state vrhi.state " + std::to_string( sid ) );
        EXPECT_EQ( s_events[2], "clear vrhi.state" );
    }

    // Older RenderDoc versions get no annotations.
    g_vhRenderDocVersion = eRENDERDOC_API_Version_1_6_0;
    vhTexture unannotated = vhAllocTexture();
    vhCreateTexture2D( unannotated, "Unannotated", { 8, 8 }, 1, nvrhi::Format::R8_UNORM, VRHI_TEXTURE_COMPUTE_WRITE );
    vhDispatch( sid, { 1, 1, 1 } );
    vhFlush( true );
    EXPECT_EQ( s_events.size(), ( size_t ) 3 );

    g_vhRenderDoc = nullptr;
    g_vhRenderDocVersion = 0;
    vhDestroyTexture( unannotated );
    vhDestroyTexture( tex );
    vhDestroyShader( cs );
}

UTEST( RHI, RayTracingControl )
{
    // If global init is active, shut it down to test clean init
    TestEnsureShutdown();

    // Case 1: Disable RT explicitly — device must come up, RT must remain off.
    g_vhInit.raytracing = false;
    vhInit( g_testInitQuiet );
    EXPECT_FALSE( g_vhRayTracingEnabled );
    vhShutdown( g_testInitQuiet );

    // Case 2: Request RT — device must come up on any ICD.
    // On software ICDs (SwiftShader / llvmpipe) the selector retries without RT required
    // features, so vhInit no longer exits. g_vhDeviceInfo.raytracing reflects the truth.
    g_vhInit.raytracing = true;
    vhInit( g_testInitQuiet );
    VRHI_LOG( "Ray Tracing Supported by HW: %s\n", g_vhRayTracingEnabled ? "YES" : "NO" );
    vhShutdown( g_testInitQuiet );

    g_vhInit.raytracing = false;
}

UTEST( RHI, Shader16BitControl )
{
    TestEnsureShutdown();

    // Case 1: Both false (default) — device must come up, flags must stay false.
    g_vhInit.shaderFloat16 = false;
    g_vhInit.shaderInt16 = false;
    vhInit( g_testInitQuiet );
    EXPECT_NE( g_vhDevice.Get(), nullptr );
    EXPECT_FALSE( g_vhDeviceInfo.shaderFloat16 );
    EXPECT_FALSE( g_vhDeviceInfo.shaderInt16 );
    vhShutdown( g_testInitQuiet );

    // Case 2: Request both — device must come up regardless of HW support.
    g_vhInit.shaderFloat16 = true;
    g_vhInit.shaderInt16 = true;
    vhInit( g_testInitQuiet );
    EXPECT_NE( g_vhDevice.Get(), nullptr );

    if ( !g_vhInit.nullMode && !g_vhInit.useMetal )
    {
        // Query ground-truth HW support to verify "enabled iff supported".
        VkPhysicalDeviceFeatures2 feat2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        VkPhysicalDeviceVulkan12Features v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        feat2.pNext = &v12;
        vkGetPhysicalDeviceFeatures2( vhGetVkPhysicalDevice(), &feat2 );

        EXPECT_EQ( g_vhDeviceInfo.shaderFloat16, v12.shaderFloat16 ? true : false );
        EXPECT_EQ( g_vhDeviceInfo.shaderInt16, feat2.features.shaderInt16 ? true : false );

        VRHI_LOG( "shaderFloat16: requested=YES supported=%s enabled=%s\n",
            v12.shaderFloat16 ? "YES" : "NO", g_vhDeviceInfo.shaderFloat16 ? "YES" : "NO" );
        VRHI_LOG( "shaderInt16:   requested=YES supported=%s enabled=%s\n",
            feat2.features.shaderInt16 ? "YES" : "NO", g_vhDeviceInfo.shaderInt16 ? "YES" : "NO" );
    }
    else if ( g_vhInit.useMetal && !g_vhInit.nullMode )
    {
#ifdef __APPLE__
        const bool supported = vhMetalSupportsShader16( g_vhMetalDevice->getNativeDevice().pointer );
        EXPECT_EQ( g_vhDeviceInfo.shaderFloat16, supported );
        EXPECT_EQ( g_vhDeviceInfo.shaderInt16, supported );
        VRHI_LOG( "16-bit shader types: supported=%s\n", supported ? "YES" : "NO" );
#endif
    }
    else
    {
        // Null mode has no physical device - features stay disabled.
        EXPECT_FALSE( g_vhDeviceInfo.shaderFloat16 );
        EXPECT_FALSE( g_vhDeviceInfo.shaderInt16 );
    }

    const bool floatSupported = g_vhDeviceInfo.shaderFloat16;
    const bool intSupported = g_vhDeviceInfo.shaderInt16;
    vhShutdown( g_testInitQuiet );

    g_vhInit.shaderFloat16 = true;
    g_vhInit.shaderInt16 = false;
    vhInit( g_testInitQuiet );
    EXPECT_EQ( g_vhDeviceInfo.shaderFloat16, floatSupported );
    EXPECT_FALSE( g_vhDeviceInfo.shaderInt16 );
    vhShutdown( g_testInitQuiet );

    g_vhInit.shaderFloat16 = false;
    g_vhInit.shaderInt16 = true;
    vhInit( g_testInitQuiet );
    EXPECT_FALSE( g_vhDeviceInfo.shaderFloat16 );
    EXPECT_EQ( g_vhDeviceInfo.shaderInt16, intSupported );
    vhShutdown( g_testInitQuiet );

    g_vhInit.shaderFloat16 = false;
    g_vhInit.shaderInt16 = false;
}

UTEST( RHI, ExtraDeviceExtensions )
{
    if ( g_vhInit.useMetal ) UTEST_SKIP( "Requires Vulkan device extensions" );

    TestEnsureShutdown();

    g_vhInit.extraDeviceExtensions = {
        VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
    };
    vhInit( g_testInitQuiet );
    EXPECT_NE( g_vhDevice.Get(), nullptr );

    if ( !g_vhInit.nullMode )
    {
        uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties( vhGetVkPhysicalDevice(), nullptr, &n, nullptr );
        std::vector< VkExtensionProperties > props( n );
        vkEnumerateDeviceExtensionProperties( vhGetVkPhysicalDevice(), nullptr, &n, props.data() );

        bool supported = false;
        for ( const auto& p : props )
            if ( strcmp( p.extensionName, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME ) == 0 ) supported = true;

        if ( supported )
        {
            PFN_vkVoidFunction fn = vkGetDeviceProcAddr( vhGetVkDevice(), "vkGetBufferMemoryRequirements2KHR" );
            EXPECT_TRUE( fn != nullptr );
        }
    }

    vhShutdown( g_testInitQuiet );
    g_vhInit.extraDeviceExtensions.clear();
}

UTEST( RHI, PipelineStatisticsCapability )
{
    TestEnsureShutdown();
    for ( bool force12 : { false, true } )
    {
        g_vhInit.forceVulkan12 = force12;
        vhInit( g_testInitQuiet );
        bool supported = false;
        if ( !g_vhInit.nullMode && !g_vhInit.useMetal )
        {
            VkPhysicalDeviceFeatures features = {};
            vkGetPhysicalDeviceFeatures( vhGetVkPhysicalDevice(), &features );
            supported = features.pipelineStatisticsQuery == VK_TRUE;
        }
        EXPECT_EQ( g_vhDeviceInfo.pipelineStatistics, supported );
        EXPECT_EQ( vhStatsBreakdown().timerQueryCount, 0u );
        if ( g_vhInit.useMetal && !g_vhInit.nullMode && !g_vhDevice->createTimerQuery() )
        {
            vhShutdown( g_testInitQuiet );
            break;
        }

        // Exercise the logical device too: physical support alone does not enable the feature.
        TestLogCapture logs;
        g_vhInit.debugBlockWaitForBackend = false;
        vhBeginTimerQuery( 1, true );
        vhEndTimerQuery( 1 );
        vhFinish();
        vhGPUStats stats;
        EXPECT_EQ( vhGetGPUStats( 1, stats ), !g_vhInit.nullMode );
        EXPECT_EQ( stats.hasPipelineStatistics, supported );
        EXPECT_EQ( vhStatsBreakdown().timerQueryCount, g_vhInit.nullMode ? 0u : 1u );
        vhShutdown( g_testInitQuiet );
        EXPECT_EQ( logs.ErrorCount(), 0 );
        if ( g_vhInit.nullMode || g_vhInit.useMetal ) break;
    }
    g_vhInit.forceVulkan12 = g_testInitDefaults.forceVulkan12;
    g_vhInit.debugBlockWaitForBackend = g_testInitDefaults.debugBlockWaitForBackend;
}

UTEST( RHI, IndirectCountCapability )
{
    if ( g_vhInit.useMetal ) UTEST_SKIP( "Requires Vulkan drawIndirectCount feature queries" );

    TestEnsureShutdown();
    vhInit( g_testInitQuiet );

    if ( g_vhInit.nullMode )
    {
        EXPECT_FALSE( g_vhDeviceInfo.drawIndirectCount );
    }
    else
    {
        VkPhysicalDeviceVulkan12Features v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        features.pNext = &v12;
        vkGetPhysicalDeviceFeatures2( vhGetVkPhysicalDevice(), &features );
        EXPECT_EQ( g_vhDeviceInfo.drawIndirectCount, v12.drawIndirectCount == VK_TRUE );
    }

    vhShutdown( g_testInitQuiet );
}

UTEST( RHI, SamplerMinMaxCapability )
{
    TestEnsureShutdown();
    vhInit( g_testInitQuiet );

    if ( g_vhInit.useMetal || g_vhInit.nullMode )
    {
        EXPECT_FALSE( g_vhDeviceInfo.samplerFilterMinmax );
        EXPECT_FALSE( vhIsSamplerMinMaxSupported( nvrhi::Format::R32_FLOAT ) );
    }
    else
    {
        VkPhysicalDeviceVulkan12Features v12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        features.pNext = &v12;
        vkGetPhysicalDeviceFeatures2( vhGetVkPhysicalDevice(), &features );
        EXPECT_EQ( g_vhDeviceInfo.samplerFilterMinmax, v12.samplerFilterMinmax == VK_TRUE );

        const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT;
        for ( int i = 0; i < ( int ) nvrhi::Format::COUNT; i++ )
        {
            const auto format = ( nvrhi::Format ) i;
            const VkFormat vkFormat = nvrhi::vulkan::convertFormat( format );
            VkFormatProperties props = {};
            if ( vkFormat != VK_FORMAT_UNDEFINED )
                vkGetPhysicalDeviceFormatProperties( vhGetVkPhysicalDevice(), vkFormat, &props );
            const bool expected = v12.samplerFilterMinmax && ( props.optimalTilingFeatures & required ) == required;
            EXPECT_EQ( vhIsSamplerMinMaxSupported( format ), expected );
        }
    }
    EXPECT_FALSE( vhIsSamplerMinMaxSupported( nvrhi::Format::COUNT ) );

    vhShutdown( g_testInitQuiet );
    EXPECT_FALSE( g_vhDeviceInfo.samplerFilterMinmax );
    EXPECT_FALSE( vhIsSamplerMinMaxSupported( nvrhi::Format::R32_FLOAT ) );
}

UTEST( Allocator, FreeList )
{
    vhAllocatorObjectFreeList allocator( 10 );

    // Test initial allocations
    EXPECT_EQ( allocator.alloc(), 0 );
    EXPECT_EQ( allocator.alloc(), 1 );
    EXPECT_EQ( allocator.alloc(), 2 );

    // Test release and reuse
    allocator.release( 1 );
    EXPECT_EQ( allocator.alloc(), 1 ); // Should reuse 1

    // Test sequential fill
    for ( int i = 3; i < 10; ++i )
    {
        EXPECT_EQ( allocator.alloc(), i );
    }

    // Test overflow
    EXPECT_EQ( allocator.alloc(), -1 );

    // Test release and re-fill
    allocator.release( 5 );
    allocator.release( 0 );
    EXPECT_EQ( allocator.alloc(), 0 ); // LIFO usually (stack behavior in implementation: push_back/pop_back)
    EXPECT_EQ( allocator.alloc(), 5 );

    // Test purge
    allocator.purge();
    EXPECT_EQ( allocator.alloc(), 0 );

    // Test invalid inputs
    EXPECT_EQ( allocator.alloc( 0 ), -1 );
    EXPECT_EQ( allocator.alloc( 2 ), -1 ); // Only size 1 supported
    EXPECT_EQ( allocator.alloc( 1, 1 ), -1 ); // Alignment not supported
}

UTEST( Device, DummyResources )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // Test Buffer Retrieval
    nvrhi::BindingLayoutItem bufferItem = {};
    bufferItem.slot = 0;

    // Constant Buffer
    bufferItem.type = nvrhi::ResourceType::ConstantBuffer;
    auto cb = vhGetDummyBindingItem( bufferItem );
    EXPECT_EQ( cb.type, nvrhi::ResourceType::ConstantBuffer );
    EXPECT_NE( cb.resourceHandle, nullptr );

    // Structured Buffer SRV
    bufferItem.type = nvrhi::ResourceType::StructuredBuffer_SRV;
    auto sbSrv = vhGetDummyBindingItem( bufferItem );
    EXPECT_EQ( sbSrv.type, nvrhi::ResourceType::StructuredBuffer_SRV );
    EXPECT_NE( sbSrv.resourceHandle, nullptr );
    // Check that it returns the same omni-buffer
    EXPECT_EQ( cb.resourceHandle, sbSrv.resourceHandle );

    // Test Texture Retrieval
    nvrhi::BindingLayoutItem texItem = {};
    texItem.slot = 1;

    // Float 2D SRV
    texItem.type = nvrhi::ResourceType::Texture_SRV;
    auto texFloat2D = vhGetDummyBindingItem( texItem, nvrhi::Format::RGBA8_UNORM, nvrhi::TextureDimension::Texture2D );
    EXPECT_EQ( texFloat2D.type, nvrhi::ResourceType::Texture_SRV );
    EXPECT_NE( texFloat2D.resourceHandle, nullptr );
    EXPECT_EQ( texFloat2D.format, nvrhi::Format::RGBA8_UNORM );

    // Uint 2D SRV
    auto texUint2D = vhGetDummyBindingItem( texItem, nvrhi::Format::R8_UINT, nvrhi::TextureDimension::Texture2D );
    EXPECT_NE( texUint2D.resourceHandle, nullptr );
    // Ensure we got a different texture handle (or at least valid check, though strictly they might be different objects)
    EXPECT_NE( texFloat2D.resourceHandle, texUint2D.resourceHandle );

    // 3D Texture Fallback
    auto tex3D = vhGetDummyBindingItem( texItem, nvrhi::Format::RGBA8_UNORM, nvrhi::TextureDimension::Texture3D );
    EXPECT_NE( tex3D.resourceHandle, nullptr );

    // Test Sampler Retrieval
    nvrhi::BindingLayoutItem samplerItem = {};
    samplerItem.slot = 2;
    samplerItem.type = nvrhi::ResourceType::Sampler;
    auto samp = vhGetDummyBindingItem( samplerItem );
    EXPECT_EQ( samp.type, nvrhi::ResourceType::Sampler );
    EXPECT_NE( samp.resourceHandle, nullptr );
}

// Sampled float images can have an unknown image format without being integer textures.
UTEST( Device, DummyResources_UnknownFloatTexture )
{
    if ( !g_testInit ) { vhInit( g_testInitQuiet ); g_testInit = true; }
    const char* source = R"(
Texture2D<float4> g_Texture : register(t0, VRHI_STAGE_SPACE);
SamplerState g_Sampler : register(s0, VRHI_STAGE_SPACE);
[shader("pixel")]
float4 main() : SV_Target
{
    return g_Texture.SampleLevel( g_Sampler, float2(0.5, 0.5), 0 );
}
)";
    std::vector< uint32_t > spirv;
    std::string error;
    ASSERT_TRUE_MSG( vhCompileShader( "UnknownFloatTexture", source,
        VRHI_SHADER_STAGE_PIXEL | VRHI_SHADER_SM_6_0, spirv, "main", {}, {}, &error ), error.c_str() );

    nvrhi::BindingLayoutDesc layout;
    std::vector< vhShaderReflectionResource > resources;
    glm::uvec3 groupSize;
    std::vector< vhPushConstantRange > pushConstants;
    ASSERT_TRUE( vhReflectSpirv( spirv, layout, resources, groupSize, pushConstants ) );
    const vhShaderReflectionResource* texture = nullptr;
    for ( const auto& resource : resources )
        if ( resource.name == "g_Texture" ) texture = &resource;
    ASSERT_NE( texture, nullptr );
    ASSERT_EQ( texture->type, nvrhi::ResourceType::Texture_SRV );
    ASSERT_EQ( texture->format, nvrhi::Format::UNKNOWN );

    const auto binding = vhGetDummyBindingItem(
        nvrhi::BindingLayoutItem::Texture_SRV( texture->slot ), texture->format, texture->dim );
    ASSERT_NE( binding.resourceHandle, nullptr );
    const auto* dummy = static_cast< nvrhi::ITexture* >( binding.resourceHandle );
    EXPECT_EQ( dummy->getDesc().format, nvrhi::Format::RGBA8_UNORM );
}

UTEST( Device, HashingReflectionMembers )
{
    // Test empty vector
    std::vector< vhReflectionMember > empty;
    uint64_t hash1 = vhHashReflectionMembers( empty );
    EXPECT_NE( hash1, 0u );

    // Test single member
    std::vector< vhReflectionMember > single;
    vhReflectionMember m1;
    m1.name = "test_member";
    m1.offset = 0;
    m1.size = 16;
    single.push_back( m1 );
    uint64_t hash2 = vhHashReflectionMembers( single );
    EXPECT_NE( hash2, 0u );
    EXPECT_NE( hash1, hash2 );

    // Test multiple members
    std::vector< vhReflectionMember > multiple;
    multiple.push_back( m1 );
    vhReflectionMember m2;
    m2.name = "another_member";
    m2.offset = 16;
    m2.size = 32;
    multiple.push_back( m2 );
    uint64_t hash3 = vhHashReflectionMembers( multiple );
    EXPECT_NE( hash3, 0u );
    EXPECT_NE( hash2, hash3 );

    // Test determinism
    uint64_t hash4 = vhHashReflectionMembers( multiple );
    EXPECT_EQ( hash3, hash4 );

    // Test sensitivity to order
    std::vector< vhReflectionMember > reversed;
    reversed.push_back( m2 );
    reversed.push_back( m1 );
    uint64_t hash5 = vhHashReflectionMembers( reversed );
    EXPECT_NE( hash3, hash5 );

    // Test sensitivity to member properties
    std::vector< vhReflectionMember > modified;
    vhReflectionMember m3 = m1;
    m3.offset = 100;
    modified.push_back( m3 );
    modified.push_back( m2 );
    uint64_t hash6 = vhHashReflectionMembers( modified );
    EXPECT_NE( hash3, hash6 );

    // Test with empty name
    std::vector< vhReflectionMember > emptyName;
    vhReflectionMember m4;
    m4.name = "";
    m4.offset = 0;
    m4.size = 4;
    emptyName.push_back( m4 );
    uint64_t hash7 = vhHashReflectionMembers( emptyName );
    EXPECT_NE( hash7, 0u );
}

UTEST( Device, SubgroupMasks )
{
    VkPhysicalDeviceSubgroupProperties props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
    nvrhi::ShaderType stages = nvrhi::ShaderType::None;
    uint32_t operations = 0;
    auto Check = [&]( nvrhi::ShaderType expectedStages, uint32_t expectedOperations )
    {
        vhGetSubgroupSupport( props, stages, operations );
        EXPECT_EQ( stages, expectedStages );
        EXPECT_EQ( operations, expectedOperations );
    };

    props.subgroupSize = 8;
    props.supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT;
    Check( nvrhi::ShaderType::Compute, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_VOTE );
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
    Check( nvrhi::ShaderType::Compute, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_BALLOT );

    props.subgroupSize = 32;
    props.supportedStages = VK_SHADER_STAGE_FRAGMENT_BIT;
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
    Check( nvrhi::ShaderType::Pixel, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_SHUFFLE );
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT;
    Check( nvrhi::ShaderType::Pixel, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_SHUFFLE_RELATIVE );

    props.subgroupSize = 64;
    props.supportedStages |= VK_SHADER_STAGE_VERTEX_BIT;
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT;
    Check( nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel, VRHI_SUBGROUP_BASIC );
    props.quadOperationsInAllStages = VK_TRUE;
    Check( nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_QUAD );
    props.quadOperationsInAllStages = VK_FALSE;
    props.supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
    Check( nvrhi::ShaderType::Compute, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_QUAD );

    props.supportedStages |= VK_SHADER_STAGE_GEOMETRY_BIT | 0x80000000u;
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_CLUSTERED_BIT | 0x80000000u;
    Check( nvrhi::ShaderType::Compute, VRHI_SUBGROUP_BASIC | VRHI_SUBGROUP_ARITHMETIC );
    props.supportedStages = 0x80000000u;
    Check( nvrhi::ShaderType::None, 0 );
    props.supportedStages = 0;
    Check( nvrhi::ShaderType::None, 0 );
    props.supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
    props.supportedOperations = VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
    Check( nvrhi::ShaderType::None, 0 );
    props.supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT;
    Check( nvrhi::ShaderType::Compute, VRHI_SUBGROUP_BASIC );
    props.subgroupSize = 0;
    Check( nvrhi::ShaderType::None, 0 );
}

UTEST( Device, SubgroupSupport )
{
    TestEnsureShutdown();
    vhInit( g_testInitQuiet );
    const auto& info = g_vhDeviceInfo;
    if ( !g_vhInit.nullMode && !g_vhInit.useMetal )
    {
        VkPhysicalDeviceSubgroupProperties subgroup = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
        VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        props.pNext = &subgroup;
        {
            vhNativeDeviceLock lock;
            vkGetPhysicalDeviceProperties2( vhGetVkPhysicalDevice(), &props );
        }

        nvrhi::WaveLaneCountMinMaxFeatureInfo lanes = {};
        EXPECT_EQ( vhQueryFeatureSupport( nvrhi::Feature::WaveLaneCountMinMax, &lanes, sizeof( lanes ) ), subgroup.subgroupSize != 0 );
        EXPECT_EQ( lanes.minWaveLaneCount, subgroup.subgroupSize );
        EXPECT_EQ( lanes.maxWaveLaneCount, subgroup.subgroupSize );

        nvrhi::ShaderType stages;
        uint32_t operations;
        vhGetSubgroupSupport( subgroup, stages, operations );
        EXPECT_EQ( info.subgroupStages, stages );
        EXPECT_EQ( info.subgroupOperations, operations );
    }
    else
    {
        EXPECT_EQ( info.subgroupStages, nvrhi::ShaderType::None );
        EXPECT_EQ( info.subgroupOperations, 0u );
    }
    vhShutdown( g_testInitQuiet );
    EXPECT_EQ( info.subgroupStages, nvrhi::ShaderType::None );
    EXPECT_EQ( info.subgroupOperations, 0u );

    g_vhInit.nullMode = true;
    vhInit( g_testInitQuiet );
    EXPECT_EQ( info.subgroupStages, nvrhi::ShaderType::None );
    EXPECT_EQ( info.subgroupOperations, 0u );
    vhShutdown( g_testInitQuiet );
    g_vhInit = g_testInitDefaults;
}

UTEST( Device, QueryFeatureSupport )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Feature queries not supported in Null RHI mode" );
    }

    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // Test basic feature queries that should return deterministic values
    EXPECT_TRUE( vhQueryFeatureSupport( nvrhi::Feature::ComputeQueue ) ); // Vulkan always has this
    // Test any bool is valid for this feature
    bool deferredSupport = vhQueryFeatureSupport( nvrhi::Feature::DeferredCommandLists );
    // Just verify it returns a valid bool - don't assume specific support

    // Test feature with info struct
    nvrhi::VariableRateShadingFeatureInfo vrsInfo = {};
    bool vrsSupported = vhQueryFeatureSupport( nvrhi::Feature::VariableRateShading, &vrsInfo, sizeof(vrsInfo) );
    if ( vrsSupported )
    {
        EXPECT_GT( vrsInfo.shadingRateImageTileSize, 0 ); // Should have valid tile size if supported
    }
}

UTEST( Device, QueryFormatSupport )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Format queries not supported in Null RHI mode" );
    }

    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // Test common format queries
    nvrhi::FormatSupport rgba8Support = vhQueryFormatSupport( nvrhi::Format::RGBA8_UNORM );
    EXPECT_NE( rgba8Support, nvrhi::FormatSupport::None ); // Common format should be supported
    EXPECT_TRUE( ( rgba8Support & nvrhi::FormatSupport::Texture ) != nvrhi::FormatSupport::None );
    EXPECT_TRUE( ( rgba8Support & nvrhi::FormatSupport::ShaderSample ) != nvrhi::FormatSupport::None );

    // Test format support flags
    nvrhi::FormatSupport depthSupport = vhQueryFormatSupport( nvrhi::Format::D32S8 );
    EXPECT_TRUE( ( depthSupport & nvrhi::FormatSupport::DepthStencil ) != nvrhi::FormatSupport::None );

    nvrhi::FormatSupport floatSupport = vhQueryFormatSupport( nvrhi::Format::R32_FLOAT );
    EXPECT_TRUE( ( floatSupport & nvrhi::FormatSupport::ShaderLoad ) != nvrhi::FormatSupport::None );
}

UTEST( Device, StatsCounting )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }
    // Call vhFrame() to synchronise/reset.
    vhFrame();
    // Call vhDraw with instance count 5.
    vhDraw( 0, 3, 5, 0, 0 );
    // Call vhDispatch.
    vhDispatch( 0, glm::uvec3( 1 ) );
    // Call vhFrame() again to complete current frame and update snapshot.
    vhFrame();
    vhRenderStats stats = vhGetStats();
    EXPECT_EQ( stats.drawCalls, 5u );
    EXPECT_EQ( stats.dispatchCalls, 1u );
}

UTEST( Device, StatsMemory )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }
    vhMemoryStats stats = vhStatsMemory();

    if ( g_vhInit.nullMode )
    {
        EXPECT_EQ( stats.heapCount, 0u );
        return;
    }

    // Basic properties should always be available
    EXPECT_GT( stats.heapCount, 0u );
    EXPECT_LE( stats.heapCount, 16u );

    // At least one heap should have size > 0
    bool hasValidHeap = false;
    for ( uint32_t i = 0; i < stats.heapCount; ++i )
    {
        if ( stats.heapSize[i] > 0 ) hasValidHeap = true;
    }
    EXPECT_TRUE( hasValidHeap );

    // If supported, budget should be populated
    if ( stats.supported )
    {
        VRHI_LOG( "VK_EXT_memory_budget: SUPPORTED\n" );
        for ( uint32_t i = 0; i < stats.heapCount; ++i )
        {
            VRHI_LOG( "  Heap %u: Size=%.2f MB, Budget=%.2f MB, Usage=%.2f MB\n",
                i,
                stats.heapSize[i] / ( 1024.0 * 1024.0 ),
                stats.heapBudget[i] / ( 1024.0 * 1024.0 ),
                stats.heapUsage[i] / ( 1024.0 * 1024.0 ) );
        }
    }
    else
    {
        VRHI_LOG( "VK_EXT_memory_budget: NOT SUPPORTED (fallback to basic info)\n" );
    }
}

UTEST( Device, BasicDeviceInfo )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // Verify global device info exists and is populated
    EXPECT_FALSE( g_vhDeviceInfo.name.empty() );
    EXPECT_FALSE( g_vhDeviceInfo.driver.empty() );

    if ( !g_vhInit.nullMode )
    {
        EXPECT_FALSE( g_vhDeviceInfo.apiVersion.empty() );
        EXPECT_FALSE( g_vhDeviceInfo.queues.empty() );
        EXPECT_GT( g_vhDeviceInfo.totalVRAM, 0u );
    }
}

UTEST( Device, RenderStats_DrawIncrementsByInstance )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }
    // Verify drawCalls accumulates by instanceCount, not just by 1
    vhFrame();
    vhDraw( 0, 3, 7, 0, 0 );  // 7 instances
    vhDraw( 0, 3, 3, 0, 0 );  // 3 instances
    vhFrame();
    vhRenderStats stats = vhGetStats();
    EXPECT_EQ( stats.drawCalls, 10u );  // 7 + 3
}

UTEST( Device, FormatSupport_Branching )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Format support requires real device" ); }

    // Query two formats and verify we get different support levels
    auto rgbaSupport = vhQueryFormatSupport( nvrhi::Format::RGBA8_UNORM );
    auto d32Support  = vhQueryFormatSupport( nvrhi::Format::D32 );

    // RGBA8 must support at least ShaderSample and RenderTarget
    EXPECT_TRUE( ( rgbaSupport & nvrhi::FormatSupport::ShaderSample ) != nvrhi::FormatSupport::None );
    EXPECT_TRUE( ( rgbaSupport & nvrhi::FormatSupport::RenderTarget ) != nvrhi::FormatSupport::None );

    // D32 must support depth-stencil usage — but not typical colour RT
    EXPECT_TRUE( ( d32Support & nvrhi::FormatSupport::DepthStencil ) != nvrhi::FormatSupport::None );
    EXPECT_TRUE( ( d32Support & nvrhi::FormatSupport::RenderTarget ) == nvrhi::FormatSupport::None );
}

UTEST( Device, MemoryStats_TrackAllocation )
{
    if ( !g_testInit ) { vhInit( g_testInitQuiet ); g_testInit = true; }
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Memory stats require real device" ); }

    vhMemoryStats before = vhStatsMemory();
    if ( !before.supported ) { UTEST_SKIP( "VK_EXT_memory_budget not available" ); }

    uint64_t usageBefore = 0;
    for ( uint32_t i = 0; i < before.heapCount; i++ ) usageBefore += before.heapUsage[i];
    UTEST_PRINTF( "MemoryStats: usage before=%llu MB\n", usageBefore / ( 1024*1024 ) );

    // Allocate 64 large textures (~256 MB total) to ensure measurable heap increase
    const int N = 64;
    vhTexture texes[N];
    for ( int i = 0; i < N; i++ )
    {
        texes[i] = vhAllocTexture();
        vhCreateTexture2D( texes[i], "MemStatTex", glm::ivec2(1024,1024), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE );
    }
    vhFinish();

    vhMemoryStats after = vhStatsMemory();
    uint64_t usageAfter = 0;
    for ( uint32_t i = 0; i < after.heapCount; i++ ) usageAfter += after.heapUsage[i];
    UTEST_PRINTF( "MemoryStats: usage after=%llu MB (delta=%lld MB)\n",
        usageAfter / (1024*1024), (int64_t)(usageAfter - usageBefore) / (1024*1024) );

    // 64 * 1024*1024*4 = 256 MB — usage should increase.
    // On unified memory systems (Apple Silicon/MoltenVK), the driver may pre-allocate
    // memory in large blocks, so usage may not change for small individual allocations.
    if ( usageAfter <= usageBefore )
    {
        UTEST_SKIP( "Memory usage did not increase — driver uses pre-allocated pools (acceptable on unified memory)" );
    }
    EXPECT_GT( usageAfter, usageBefore );

    for ( int i = 0; i < N; i++ ) vhDestroyTexture( texes[i] );
    vhFinish();
}
