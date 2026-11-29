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

#include <cstdlib>
#ifndef _WIN32
#include <unistd.h>
#endif

#define RGFW_IMPLEMENTATION

#if defined(__linux__)
    #include <X11/Xlib.h>
    #include <X11/Xresource.h>
#endif

#include "RGFW.h"

#if defined(__linux__)
    // Undefine X11 macros that conflict with nvrhi enums
    #undef None
    #undef Always
    #undef TileShape
#endif

#include "test.h"
#include <vrhi_internal.h>
#include <vrhi.h>

#if defined(__APPLE__)
#include "test_gpu_gate.h"
#include <memory>
#endif

static bool g_testRGFWInitialised = false;

static RGFW_window* TestCreateWindow( const char* name, int x, int y, int width, int height, RGFW_windowFlags flags )
{
    if ( !g_testRGFWInitialised )
    {
        if ( RGFW_init( "vrhi_test", 0 ) != 0 ) return nullptr;
        g_testRGFWInitialised = true;
    }
    return RGFW_createWindow( name, x, y, width, height, flags );
}

void TestShutdownWindowSystem()
{
    if ( !g_testRGFWInitialised ) return;
    RGFW_deinit();
    g_testRGFWInitialised = false;
}

static const char* TestWindowSkipReason()
{
    if ( g_vhInit.nullMode ) return "Window tests not supported in null/headless mode";
#if defined(__linux__)
    const char* display = std::getenv( "DISPLAY" );
    if ( display == nullptr || display[0] == '\0' ) return "No DISPLAY detected, skipping window test";
    Display* xdisp = XOpenDisplay( display );
    if ( !xdisp ) return "XOpenDisplay failed, skipping window test";
    XCloseDisplay( xdisp );
#endif
#if defined(__APPLE__)
    if ( std::getenv( "CI" ) != nullptr || std::getenv( "GITHUB_ACTIONS" ) != nullptr )
        return "CI environment detected, skipping window test";
#endif
    return nullptr;
}

static void TestGetNativeWindowHandles( RGFW_window* window, void*& nativeWindow, void*& nativeDisplay )
{
    nativeWindow = nullptr;
    nativeDisplay = nullptr;
#if defined(_WIN32)
    nativeWindow = RGFW_window_getHWND( window );
#elif defined(__linux__)
    nativeWindow = ( void* ) RGFW_window_getWindow_X11( window );
    nativeDisplay = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* layer = RGFW_getLayer_OSX();
    RGFW_window_setLayer_OSX( window, layer );
    nativeWindow = layer;
#endif
}

static void TestInitWindowed( void* nativeWindow, void* nativeDisplay, int width, int height, bool vsync = false, bool scrgb = false )
{
    TestEnsureShutdown();
    g_vhInit = vhInitData{};
    g_vhInit.resolution = glm::ivec2( width, height );
    g_vhInit.windowHandle = nativeWindow;
    g_vhInit.displayHandle = nativeDisplay;
    g_vhInit.headless = false;
    g_vhInit.vsync = vsync;
    g_vhInit.scrgb = scrgb;
    g_vhInit.useMetal = g_testInitDefaults.useMetal;
    vhInit( false );
    g_testInit = true;
}

static void TestClearWindowBackbuffer( vhTexture backbuffer, int width, int height )
{
    vhState state;
    state.SetColourAttachment( 0, backbuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
        .SetViewRect( glm::vec4( 0, 0, width, height ) )
        .SetViewScissor( glm::vec4( 0, 0, width, height ) )
        .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 0.25f, 0.5f, 0.75f, 1.0f ) );
    vhSetState( 0, state );
    vhClear( 0, VRHI_CLEAR_COLOR );
}

static void TestResizeWindow( RGFW_window* window, void* nativeDisplay, VkSurfaceKHR surface, int width, int height )
{
    RGFW_window_resize( window, width, height );
#if defined(__linux__)
    Display* display = ( Display* ) nativeDisplay;
    XSync( display, False );
    VkSurfaceCapabilitiesKHR caps = {};
    for ( int retry = 0; retry < 100; ++retry )
    {
        RGFW_event event;
        RGFW_window_checkEvent( window, &event );
        XSync( display, False );
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR( g_vulkanPhysicalDevice, surface, &caps );
        if ( caps.currentExtent.width == ( uint32_t ) width && caps.currentExtent.height == ( uint32_t ) height )
            break;
        usleep( 10000 );
    }
#endif
}

UTEST( Window, SwapchainClear )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Window tests not supported in null/headless mode" );
    }
#if defined(__linux__)
    {
        const char* display = std::getenv( "DISPLAY" );
        if ( display == nullptr || display[0] == '\0' )
        {
            UTEST_SKIP( "No DISPLAY detected, skipping window test" );
        }
        Display* xdisp = XOpenDisplay( display );
        if ( !xdisp )
        {
            UTEST_SKIP( "XOpenDisplay failed, skipping window test" );
        }
        XCloseDisplay( xdisp );
    }
#endif

#if defined(__APPLE__)
    // On macOS in terminal/CI environments, window creation may hang or fail
    if ( std::getenv( "CI" ) != nullptr || std::getenv( "GITHUB_ACTIONS" ) != nullptr )
    {
        UTEST_SKIP( "CI environment detected, skipping window test" );
    }
#endif

    // Create RGFW Window
    RGFW_window* win = TestCreateWindow( "VRHI Test", 128, 128, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( win != nullptr );

    // Get Native Handles
    void* nativeWindow = nullptr;
    void* nativeDisplay = nullptr;

#if defined(_WIN32)
    nativeWindow = RGFW_window_getHWND( win );
#elif defined(__linux__)
    nativeWindow = ( void* ) RGFW_window_getWindow_X11( win );
    nativeDisplay = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* layer = RGFW_getLayer_OSX();
    RGFW_window_setLayer_OSX( win, layer );
    nativeWindow = layer;
#endif

    // Re-init VRHI with window
    TestEnsureShutdown();
    g_vhInit.resolution = { 128, 128 };
    g_vhInit.headless = false;
    g_vhInit.windowHandle = nativeWindow;
    g_vhInit.displayHandle = nativeDisplay;
    g_vhInit.vsync = true;

    vhInit( false );
    g_testInit = true; // Mark as initialized so TestEnsureShutdown cleans it up

    // Verify
    vhTexture backBuffer = vhGetBackbuffer();
    ASSERT_TRUE( backBuffer != VRHI_INVALID_HANDLE );

    glm::uvec2 size = vhGetWindowSize();
    ASSERT_EQ( size.x, 128 );
    ASSERT_EQ( size.y, 128 );

    // Fill with Magenta loop
    // In a real test we might grab a screenshot, but for now we just verify it runs and presents.
    for ( int i = 0; i < 3; ++i ) 
    {
        // Poll events
        RGFW_event event;
        RGFW_window_checkEvent( win, &event );
        if ( RGFW_window_shouldClose( win ) )
            break;

        // Prepare Frame
        backBuffer = vhGetBackbuffer();

        // Clear
        vhBeginMarker( "Clear" );
        vhState state;
        state.SetColourAttachment( 0, backBuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
            .SetViewRect( glm::vec4( 0, 0, 128, 128 ) )
            .SetViewScissor( glm::vec4( 0, 0, 128, 128 ) )
            .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 1.0f, 0.0f, 1.0f, 1.0f ) );
        
        vhSetState( 0, state ); 
        
        vhClear( 0, VRHI_CLEAR_COLOR );
        vhEndMarker();

        if ( !vhFrame() ) break;
    }

    // Reset state ID 0 to avoid polluting other tests
    vhState s;
    vhSetState( 0, s.DirtyAll() );

    TestEnsureShutdown();

    RGFW_window_close( win );
}

UTEST( Window, ResizeSwapchain )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Window tests not supported in null/headless mode" );
    }
#if defined(__linux__)
    {
        const char* display = std::getenv( "DISPLAY" );
        if ( display == nullptr || display[0] == '\0' )
        {
            UTEST_SKIP( "No DISPLAY detected, skipping window test" );
        }
        Display* xdisp = XOpenDisplay( display );
        if ( !xdisp )
        {
            UTEST_SKIP( "XOpenDisplay failed, skipping window test" );
        }
        XCloseDisplay( xdisp );
    }
#endif

#if defined(__APPLE__)
    // On macOS in terminal/CI environments, window creation may hang or fail
    if ( std::getenv( "CI" ) != nullptr || std::getenv( "GITHUB_ACTIONS" ) != nullptr )
    {
        UTEST_SKIP( "CI environment detected, skipping window test" );
    }
#endif

    // Create RGFW Window with allow resize flag
    RGFW_window* win = TestCreateWindow( "VRHI Test Resize", 128, 128, 128, 128, 0 );
    ASSERT_TRUE( win != nullptr );

    // Get Native Handles
    void* nativeWindow = nullptr;
    void* nativeDisplay = nullptr;

#if defined(_WIN32)
    nativeWindow = RGFW_window_getHWND( win );
#elif defined(__linux__)
    nativeWindow = ( void* ) RGFW_window_getWindow_X11( win );
    nativeDisplay = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* layer = RGFW_getLayer_OSX();
    RGFW_window_setLayer_OSX( win, layer );
    nativeWindow = layer;
#endif

    // Re-init VRHI with window
    TestEnsureShutdown();
    g_vhInit.resolution = { 128, 128 };
    g_vhInit.headless = false;
    g_vhInit.windowHandle = nativeWindow;
    g_vhInit.displayHandle = nativeDisplay;
    g_vhInit.vsync = true;

    vhInit( false );
    g_testInit = true;

    // Render a few frames
    for ( int i = 0; i < 3; ++i )
    {
        RGFW_event event;
        RGFW_window_checkEvent( win, &event );
        if ( RGFW_window_shouldClose( win ) )
            break;

        vhTexture backBuffer = vhGetBackbuffer();
        vhState state;
        state.SetColourAttachment( 0, backBuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
            .SetViewRect( glm::vec4( 0, 0, 128, 128 ) )
            .SetViewScissor( glm::vec4( 0, 0, 128, 128 ) )
            .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 0.0f, 1.0f, 0.0f, 1.0f ) );

        vhSetState( 0, state );
        vhClear( 0, VRHI_CLEAR_COLOR );

        if ( !vhFrame() ) break;
    }

    // Resize OS window to 256x256. On X11 the resize is async; pump events and query
    // the surface capabilities until they reflect the new size before calling vhResize.
    RGFW_window_resize( win, 256, 256 );
#if defined(__linux__)
    {
        Display* dpy = (Display*)nativeDisplay;
        XSync( dpy, False );
        // Poll until VkSurfaceCapabilitiesKHR.currentExtent matches the new size, up to 1 second.
        VkSurfaceCapabilitiesKHR caps{};
        for ( int retry = 0; retry < 100; ++retry )
        {
            RGFW_event evt;
            RGFW_window_checkEvent( win, &evt );
            XSync( dpy, False );
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR( g_vulkanPhysicalDevice, g_vhSwapchains[g_vhPrimarySwapchain].surface, &caps );
            if ( caps.currentExtent.width == 256 && caps.currentExtent.height == 256 )
                break;
            usleep( 10000 ); // 10ms
        }
    }
#endif

    // Resize to 256x256
    vhResize( 256, 256 );

    // Verify size changed
    glm::uvec2 newSize = vhGetWindowSize();
    ASSERT_EQ( newSize.x, 256 );
    ASSERT_EQ( newSize.y, 256 );

    // Verify vhGetWindowSize returns same
    glm::uvec2 windowSize = vhGetWindowSize();
    ASSERT_EQ( windowSize.x, 256 );
    ASSERT_EQ( windowSize.y, 256 );

    // Render a few more frames with new size
    for ( int i = 0; i < 3; ++i )
    {
        RGFW_event event;
        RGFW_window_checkEvent( win, &event );
        if ( RGFW_window_shouldClose( win ) )
            break;

        vhTexture backBuffer = vhGetBackbuffer();
        vhState state;
        state.SetColourAttachment( 0, backBuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
            .SetViewRect( glm::vec4( 0, 0, 256, 256 ) )
            .SetViewScissor( glm::vec4( 0, 0, 256, 256 ) )
            .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 0.0f, 0.0f, 1.0f, 1.0f ) );

        vhSetState( 0, state );
        vhClear( 0, VRHI_CLEAR_COLOR );

        if ( !vhFrame() ) break;
    }

    // Resize OS window back to 128x128 before resizing swapchain.
    RGFW_window_resize( win, 128, 128 );
#if defined(__linux__)
    {
        Display* dpy = (Display*)nativeDisplay;
        XSync( dpy, False );
        VkSurfaceCapabilitiesKHR caps{};
        for ( int retry = 0; retry < 100; ++retry )
        {
            RGFW_event evt;
            RGFW_window_checkEvent( win, &evt );
            XSync( dpy, False );
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR( g_vulkanPhysicalDevice, g_vhSwapchains[g_vhPrimarySwapchain].surface, &caps );
            if ( caps.currentExtent.width == 128 && caps.currentExtent.height == 128 )
                break;
            usleep( 10000 );
        }
    }
#endif

    // Resize back to original
    vhResize( 128, 128 );

    // Verify size restored
    newSize = vhGetWindowSize();
    ASSERT_EQ( newSize.x, 128 );
    ASSERT_EQ( newSize.y, 128 );

    // Render a final frame
    vhTexture backBuffer = vhGetBackbuffer();
    vhState state;
    state.SetColourAttachment( 0, backBuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
        .SetViewRect( glm::vec4( 0, 0, 128, 128 ) )
        .SetViewScissor( glm::vec4( 0, 0, 128, 128 ) )
        .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 1.0f, 1.0f, 0.0f, 1.0f ) );

    vhSetState( 0, state );
    vhClear( 0, VRHI_CLEAR_COLOR );
    vhFrame();

    // Reset state ID 0 to avoid polluting other tests
    vhState s;
    vhSetState( 0, s.DirtyAll() );

    // See SwapchainClear: shut down VRHI before destroying the window so the
    // Vulkan surface doesn't outlive the X11 Window it was created against.
    TestEnsureShutdown();

    RGFW_window_close( win );
}

UTEST( Window, FrameNumber )
{
    // Ensure clean state
    TestEnsureShutdown();
    g_vhInit.headless = true;
    vhInit( false );
    g_testInit = true;
 
    ASSERT_EQ( vhGetFrameNumber(), 0u );
 
    for ( uint64_t i = 0; i < 10; ++i )
    {
        EXPECT_EQ( vhGetFrameNumber(), i );
        vhFrame();
        EXPECT_EQ( vhGetFrameNumber(), i + 1 );
    }
}

UTEST( Window, HeadlessBackbuffer )
{
    if ( g_testInitDefaults.nullMode ) { UTEST_SKIP( "Backbuffer requires GPU" ); }
    TestEnsureShutdown();
    g_vhInit.headless = true;
    g_vhInit.nullMode = false;
    g_vhInit.resolution = glm::ivec2( 1280, 720 );
    vhInit( true );
    g_testInit = true;

    EXPECT_NE( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 1280, 720 ) );

    vhResize( 800, 600 );
    EXPECT_NE( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 800, 600 ) );

    TestEnsureShutdown();
}

UTEST( Window, HeadlessSwapchainDestroyReleasesBackbuffer )
{
    if ( g_testInitDefaults.nullMode ) UTEST_SKIP( "Backbuffer requires GPU" );

    TestEnsureShutdown();
    g_vhInit.headless = true;
    vhInit( true );
    g_testInit = true;

    const size_t textureCount = g_vhTextureIDValid.size();
    const vhSwapchainID swapchain = vhCreateSwapchain( nullptr, nullptr, 64, 64 );
    EXPECT_NE( swapchain, VRHI_INVALID_SWAPCHAIN );
    EXPECT_NE( vhGetSwapchainBackbuffer( swapchain ), VRHI_INVALID_HANDLE );
    EXPECT_EQ( g_vhTextureIDValid.size(), textureCount + 1 );

    vhDestroySwapchain( swapchain );
    EXPECT_EQ( g_vhTextureIDValid.size(), textureCount );

    TestEnsureShutdown();
}

UTEST( Window, HeadlessBackbufferRender )
{
    if ( g_testInitDefaults.nullMode ) { UTEST_SKIP( "Backbuffer rendering requires GPU" ); }
    TestEnsureShutdown();
    g_vhInit.headless = true;
    g_vhInit.nullMode = false;
    g_vhInit.resolution = glm::ivec2( 640, 480 );
    vhInit( true );
    g_testInit = true;

    vhTexture backbuffer = vhGetBackbuffer();
    EXPECT_NE( backbuffer, VRHI_INVALID_HANDLE );

    vhState state;
    state.SetColourAttachment( 0, backbuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
        .SetViewRect( glm::vec4( 0, 0, 640, 480 ) )
        .SetViewScissor( glm::vec4( 0, 0, 640, 480 ) )
        .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 1.0f, 0.0f, 1.0f, 1.0f ) );

    bool ok = vhSetState( 0, state );
    EXPECT_TRUE( ok );

    vhClear( 0, VRHI_CLEAR_COLOR );
    vhFlush();

    TestEnsureShutdown();
}

UTEST( Window, HeadlessBackbufferBlit )
{
    if ( g_testInitDefaults.nullMode ) { UTEST_SKIP( "Backbuffer blit requires GPU" ); }
    TestEnsureShutdown();
    g_vhInit.headless = true;
    g_vhInit.nullMode = false;
    g_vhInit.resolution = glm::ivec2( 64, 64 );
    vhInit( true );
    g_testInit = true;

    vhTexture backbuffer = vhGetBackbuffer();
    ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );

    // Render a distinctive colour into the backbuffer (registered via RegisterInternalTexture).
    vhState state;
    state.SetColourAttachment( 0, backbuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
        .SetViewRect( glm::vec4( 0, 0, 64, 64 ) )
        .SetViewScissor( glm::vec4( 0, 0, 64, 64 ) )
        .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 1.0f, 0.0f, 0.0f, 1.0f ) );
    EXPECT_TRUE( vhSetState( 0, state ) );
    vhClear( 0, VRHI_CLEAR_COLOR );
    vhFinish();

    // Blit the backbuffer into an owned BGRA8 staging texture, then read that back. Direct
    // readback of the backbuffer is not supported (state-tracking caveat); blit-then-read is.
    vhTexture staging = vhAllocTexture();
    vhCreateTexture2D( staging, "BackbufferStaging", glm::ivec2( 64, 64 ), 1, nvrhi::Format::BGRA8_UNORM, VRHI_TEXTURE_NONE );
    vhBlitTexture( staging, backbuffer );
    vhFinish();

    vhMem readData;
    vhReadTextureSlow( staging, 0, 0, &readData );
    vhFinish();

    ASSERT_GE( readData.size(), ( size_t ) ( 64 * 64 * 4 ) );
    int32_t offset = ( 32 * 64 + 32 ) * 4; // BGRA byte order: B=0, G=0, R=255, A=255
    EXPECT_EQ( readData[offset + 0], 0 );
    EXPECT_EQ( readData[offset + 1], 0 );
    EXPECT_EQ( readData[offset + 2], 255 );
    EXPECT_EQ( readData[offset + 3], 255 );

    vhDestroyTexture( staging );
    vhFinish();

    // Reset state ID 0 to avoid polluting other tests
    vhState s;
    vhSetState( 0, s.DirtyAll() );
    TestEnsureShutdown();
}

UTEST( Window, HeadlessBackbufferInitShutdownChurn )
{
    if ( g_testInitDefaults.nullMode ) { UTEST_SKIP( "Backbuffer churn requires GPU" ); }
    for ( int i = 0; i < 8; ++i )
    {
        TestEnsureShutdown();

        g_vhInit.headless = true;
        g_vhInit.nullMode = false;
        g_vhInit.resolution = glm::ivec2( 320 + ( i * 32 ), 240 + ( i * 16 ) );
        vhInit( true );
        g_testInit = true;

        vhTexture backbuffer = vhGetBackbuffer();
        EXPECT_NE( backbuffer, VRHI_INVALID_HANDLE );
        EXPECT_EQ( vhGetWindowSize(), glm::uvec2( g_vhInit.resolution ) );

        vhState state;
        state.SetColourAttachment( 0, backbuffer, 0, 0, nvrhi::Format::UNKNOWN, false )
            .SetViewRect( glm::vec4( 0, 0, g_vhInit.resolution.x, g_vhInit.resolution.y ) )
            .SetViewScissor( glm::vec4( 0, 0, g_vhInit.resolution.x, g_vhInit.resolution.y ) )
            .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 0.0f, 0.25f * i, 1.0f, 1.0f ) );

        bool ok = vhSetState( 0, state );
        EXPECT_TRUE( ok );

        vhClear( 0, VRHI_CLEAR_COLOR );
        vhFlush();
        TestEnsureShutdown();
    }
}

UTEST( Window, HeadlessHDRQueriesUnsupported )
{
    TestEnsureShutdown();
    EXPECT_FALSE( vhIsHDR10Supported() );
    EXPECT_FALSE( vhIsScRGBSupported() );

    g_vhInit.headless = true;
    vhInit( false );
    g_testInit = true;
    vhTexture backbuffer = vhGetBackbuffer();
    ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );

    EXPECT_FALSE( vhIsHDR10Supported() );
    EXPECT_FALSE( vhIsScRGBSupported() );
    EXPECT_EQ( vhGetBackbuffer(), backbuffer );

    TestEnsureShutdown();
    EXPECT_FALSE( vhIsHDR10Supported() );
    EXPECT_FALSE( vhIsScRGBSupported() );
}

UTEST( Window, ResizeDuringDraws )
{
    if ( g_testInitDefaults.nullMode ) { UTEST_SKIP( "Resize during draws requires GPU" ); }
#if defined(__APPLE__)
    if ( !g_vhInit.useMetal ) UTEST_SKIP( "Resizing with active command buffers can lose the MoltenVK device" );
#endif
    TestEnsureShutdown();
    g_vhInit.headless = true;
    g_vhInit.resolution = glm::ivec2( 128, 128 );
    vhInit( true );
    g_testInit = true;

    vhTexture rt = vhAllocTexture();
    vhCreateTexture2D( rt, "ResizeTex", glm::ivec2(32,32), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT );
    vhFinish();

    // Draw something, then resize mid-stream, then draw again — must not crash.
    for ( int i = 0; i < 3; i++ )
    {
        vhState state;
        state.SetColourAttachment(0, rt).SetViewRect(glm::vec4(0,0,32,32))
             .SetViewClear(VRHI_CLEAR_COLOR, glm::vec4(0));
        vhSetState(100, state);
        vhClear(100, VRHI_CLEAR_COLOR);
        vhFlush();

        glm::ivec2 newSize(64 + i * 32, 64 + i * 32);
        vhResize(newSize.x, newSize.y);
        EXPECT_EQ( vhGetWindowSize(), glm::uvec2(newSize) );
    }

    vhDestroyTexture(rt);
    TestEnsureShutdown();
    g_testInit = false;
}

UTEST( Window, TwoWindowsPresent )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Window tests not supported in null/headless mode" );
    }
#if defined(__linux__)
    {
        const char* display = std::getenv( "DISPLAY" );
        if ( display == nullptr || display[0] == '\0' )
        {
            UTEST_SKIP( "No DISPLAY detected, skipping window test" );
        }
        Display* xdisp = XOpenDisplay( display );
        if ( !xdisp )
        {
            UTEST_SKIP( "XOpenDisplay failed, skipping window test" );
        }
        XCloseDisplay( xdisp );
    }
#endif

    TestEnsureShutdown();
    g_vhInit = vhInitData{};
    g_vhInit.useMetal = g_testInitDefaults.useMetal;
    g_vhInit.resolution = glm::ivec2( 128, 128 );
    g_vhInit.vsync = false;
    vhInit( false );
    g_testInit = true;

    RGFW_window* win1 = TestCreateWindow( "VRHI Window 1", 0, 0, 128, 128, RGFW_windowNoResize );
    RGFW_window* win2 = TestCreateWindow( "VRHI Window 2", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( win1 != nullptr );
    ASSERT_TRUE( win2 != nullptr );

    void* nativeWin1 = nullptr;
    void* nativeDisp = nullptr;
    void* nativeWin2 = nullptr;
#if defined(_WIN32)
    nativeWin1 = RGFW_window_getHWND( win1 );
    nativeWin2 = RGFW_window_getHWND( win2 );
#elif defined(__linux__)
    nativeWin1 = ( void* ) RGFW_window_getWindow_X11( win1 );
    nativeWin2 = ( void* ) RGFW_window_getWindow_X11( win2 );
    nativeDisp = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* layer1 = RGFW_getLayer_OSX(); RGFW_window_setLayer_OSX( win1, layer1 );
    void* layer2 = RGFW_getLayer_OSX(); RGFW_window_setLayer_OSX( win2, layer2 );
    nativeWin1 = layer1;
    nativeWin2 = layer2;
#endif

    vhSwapchainID sc1 = vhCreateSwapchain( nativeWin1, nativeDisp, 200, 150 );
    vhSwapchainID sc2 = vhCreateSwapchain( nativeWin2, nativeDisp, 256, 192 );
    ASSERT_NE( sc1, VRHI_INVALID_SWAPCHAIN );
    ASSERT_NE( sc2, VRHI_INVALID_SWAPCHAIN );
    ASSERT_NE( sc1, sc2 );
    EXPECT_EQ( vhGetSwapchainSize( sc1 ).x, 200 );
    EXPECT_EQ( vhGetSwapchainSize( sc2 ).x, 256 );

    for ( int i = 0; i < 3; ++i )
    {
        vhTexture bb1 = vhGetSwapchainBackbuffer( sc1 );
        vhTexture bb2 = vhGetSwapchainBackbuffer( sc2 );
        EXPECT_NE( bb1, VRHI_INVALID_HANDLE );
        EXPECT_NE( bb2, VRHI_INVALID_HANDLE );

        EXPECT_TRUE( vhPresentSwapchain( sc1 ) );
        EXPECT_TRUE( vhPresentSwapchain( sc2 ) );

        vhFlush();
    }

    vhDestroySwapchain( sc1 );
    vhDestroySwapchain( sc2 );
    TestEnsureShutdown();

    RGFW_window_close( win1 );
    RGFW_window_close( win2 );
}

UTEST( Window, OutOfDateRecreate )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Window tests not supported in null/headless mode" );
    }
#if defined(__linux__)
    {
        const char* display = std::getenv( "DISPLAY" );
        if ( display == nullptr || display[0] == '\0' )
        {
            UTEST_SKIP( "No DISPLAY detected, skipping window test" );
        }
        Display* xdisp = XOpenDisplay( display );
        if ( !xdisp )
        {
            UTEST_SKIP( "XOpenDisplay failed, skipping window test" );
        }
        XCloseDisplay( xdisp );
    }
#endif

    TestEnsureShutdown();
    g_vhInit = vhInitData{};
    g_vhInit.useMetal = g_testInitDefaults.useMetal;
    g_vhInit.resolution = glm::ivec2( 128, 128 );
    g_vhInit.vsync = false;
    vhInit( false );
    g_testInit = true;

    RGFW_window* win = TestCreateWindow( "VRHI OOD", 0, 0, 128, 128, 0 );
    ASSERT_TRUE( win != nullptr );

    void* nativeWin = nullptr;
    void* nativeDisp = nullptr;
#if defined(_WIN32)
    nativeWin = RGFW_window_getHWND( win );
#elif defined(__linux__)
    nativeWin = ( void* ) RGFW_window_getWindow_X11( win );
    nativeDisp = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* layer = RGFW_getLayer_OSX(); RGFW_window_setLayer_OSX( win, layer );
    nativeWin = layer;
#endif

    vhSwapchainID sc = vhCreateSwapchain( nativeWin, nativeDisp, 128, 128 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );

    EXPECT_TRUE( vhPresentSwapchain( sc ) );

    vhResizeSwapchain( sc, 256, 192 );
    EXPECT_EQ( vhGetSwapchainSize( sc ).x, 256 );

    for ( int i = 0; i < 3; ++i )
    {
        vhTexture bb = vhGetSwapchainBackbuffer( sc );
        EXPECT_NE( bb, VRHI_INVALID_HANDLE );
        EXPECT_TRUE( vhPresentSwapchain( sc ) );
        vhFlush();
    }

    vhDestroySwapchain( sc );
    TestEnsureShutdown();

    RGFW_window_close( win );
}

UTEST( Window, DestroySecondaryDuringPrimaryFrameInFlight )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Window tests not supported in null/headless mode" );
    }
#if defined(__linux__)
    {
        const char* display = std::getenv( "DISPLAY" );
        if ( display == nullptr || display[0] == '\0' )
        {
            UTEST_SKIP( "No DISPLAY detected, skipping window test" );
        }
        Display* xdisp = XOpenDisplay( display );
        if ( !xdisp )
        {
            UTEST_SKIP( "XOpenDisplay failed, skipping window test" );
        }
        XCloseDisplay( xdisp );
    }
#endif

    TestEnsureShutdown();
    g_vhInit = vhInitData{};
    g_vhInit.useMetal = g_testInitDefaults.useMetal;
    g_vhInit.resolution = glm::ivec2( 128, 128 );
    g_vhInit.vsync = false;
    vhInit( false );
    g_testInit = true;

    RGFW_window* winP = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, RGFW_windowNoResize );
    RGFW_window* winS = TestCreateWindow( "VRHI Secondary", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( winP != nullptr && winS != nullptr );

    void* nP = nullptr, * nS = nullptr, * nD = nullptr;
#if defined(_WIN32)
    nP = RGFW_window_getHWND( winP );
    nS = RGFW_window_getHWND( winS );
#elif defined(__linux__)
    nP = ( void* ) RGFW_window_getWindow_X11( winP );
    nS = ( void* ) RGFW_window_getWindow_X11( winS );
    nD = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* lP = RGFW_getLayer_OSX(); RGFW_window_setLayer_OSX( winP, lP );
    void* lS = RGFW_getLayer_OSX(); RGFW_window_setLayer_OSX( winS, lS );
    nP = lP; nS = lS;
#endif

    vhSwapchainID scS = vhCreateSwapchain( nS, nD, 128, 128 );
    ASSERT_NE( scS, VRHI_INVALID_SWAPCHAIN );

    // Submit GPU work for primary + secondary, then destroy secondary while in-flight.
    EXPECT_TRUE( vhPresentSwapchain( scS ) );
    EXPECT_TRUE( vhFrame() );
    EXPECT_TRUE( vhPresentSwapchain( scS ) );

    vhDestroySwapchain( scS );
    EXPECT_EQ( g_vhSwapchains.count( scS ), ( size_t ) 0 );

    // Primary must keep working after secondary is gone.
    EXPECT_NE( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    for ( int i = 0; i < 3; ++i )
    {
        EXPECT_TRUE( vhFrame() );
        vhFlush();
    }

    TestEnsureShutdown();
    RGFW_window_close( winP );
    RGFW_window_close( winS );
}

UTEST( Window, ResizeDuringInFlightFrame )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Window tests not supported in null/headless mode" );
    }
#if defined(__linux__)
    {
        const char* display = std::getenv( "DISPLAY" );
        if ( display == nullptr || display[0] == '\0' )
        {
            UTEST_SKIP( "No DISPLAY detected, skipping window test" );
        }
        Display* xdisp = XOpenDisplay( display );
        if ( !xdisp )
        {
            UTEST_SKIP( "XOpenDisplay failed, skipping window test" );
        }
        XCloseDisplay( xdisp );
    }
#endif

    TestEnsureShutdown();
    g_vhInit = vhInitData{};
    g_vhInit.useMetal = g_testInitDefaults.useMetal;
    g_vhInit.resolution = glm::ivec2( 128, 128 );
    g_vhInit.vsync = false;
    vhInit( false );
    g_testInit = true;

    RGFW_window* win = TestCreateWindow( "VRHI ResizeInflight", 0, 0, 128, 128, 0 );
    ASSERT_TRUE( win != nullptr );

    void* nW = nullptr, * nD = nullptr;
#if defined(_WIN32)
    nW = RGFW_window_getHWND( win );
#elif defined(__linux__)
    nW = ( void* ) RGFW_window_getWindow_X11( win );
    nD = RGFW_getDisplay_X11();
#elif defined(__APPLE__)
    void* l = RGFW_getLayer_OSX(); RGFW_window_setLayer_OSX( win, l );
    nW = l;
#endif

    vhSwapchainID sc = vhCreateSwapchain( nW, nD, 128, 128 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );

    // Submit present, then resize before next frame's wait completes (vhResize calls vhFinish).
    for ( int i = 0; i < 5; ++i )
    {
        EXPECT_TRUE( vhPresentSwapchain( sc ) );
        vhResizeSwapchain( sc, 160 + i * 32, 160 + i * 32 );
        EXPECT_EQ( vhGetSwapchainSize( sc ).x, 160u + i * 32u );
    }

    vhDestroySwapchain( sc );
    TestEnsureShutdown();
    RGFW_window_close( win );
}

UTEST( Swapchain, ZeroSizeCreateThenRestore )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, RGFW_windowNoResize );
    RGFW_window* secondary = TestCreateWindow( "VRHI Secondary", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( primary != nullptr && secondary != nullptr );

    void* primaryWindow; void* primaryDisplay;
    void* secondaryWindow; void* secondaryDisplay;
    TestGetNativeWindowHandles( primary, primaryWindow, primaryDisplay );
    TestGetNativeWindowHandles( secondary, secondaryWindow, secondaryDisplay );
    TestInitWindowed( primaryWindow, primaryDisplay, 128, 128 );

    vhSwapchainID sc = vhCreateSwapchain( secondaryWindow, secondaryDisplay, 0, 0 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );
    EXPECT_EQ( vhGetSwapchainSize( sc ), glm::uvec2( 0, 0 ) );
    if ( g_vhInit.useMetal ) EXPECT_FALSE( vhPresentSwapchain( sc ) );

    vhResizeSwapchain( sc, 128, 128 );
    EXPECT_EQ( vhGetSwapchainSize( sc ), glm::uvec2( 128, 128 ) );
    vhTexture backbuffer = vhGetSwapchainBackbuffer( sc );
    ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );
    TestClearWindowBackbuffer( backbuffer, 128, 128 );
    EXPECT_TRUE( vhPresentSwapchain( sc ) );
    EXPECT_TRUE( vhFrame() );

    vhDestroySwapchain( sc );
    TestEnsureShutdown();
    RGFW_window_close( secondary );
    RGFW_window_close( primary );
}

UTEST( Swapchain, ResizeDoesNotAccumulateTextureIDs )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, 0 );
    RGFW_window* secondary = TestCreateWindow( "VRHI Secondary", 0, 0, 128, 128, 0 );
    ASSERT_TRUE( primary != nullptr && secondary != nullptr );

    void* primaryWindow; void* primaryDisplay;
    void* secondaryWindow; void* secondaryDisplay;
    TestGetNativeWindowHandles( primary, primaryWindow, primaryDisplay );
    TestGetNativeWindowHandles( secondary, secondaryWindow, secondaryDisplay );
    TestInitWindowed( primaryWindow, primaryDisplay, 128, 128 );

    size_t baseline = g_vhTextureIDValid.size();
    vhSwapchainID sc = vhCreateSwapchain( secondaryWindow, secondaryDisplay, 128, 128 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );

    for ( int size : { 160, 192, 224, 256 } )
    {
        TestResizeWindow( secondary, secondaryDisplay, g_vhSwapchains[sc].surface, size, size );
        vhResizeSwapchain( sc, size, size );
        EXPECT_EQ( g_vhTextureIDValid.size(), baseline + g_vhSwapchains[sc].textures.size() );
    }

    vhDestroySwapchain( sc );
    EXPECT_EQ( g_vhTextureIDValid.size(), baseline );

    TestEnsureShutdown();
    RGFW_window_close( secondary );
    RGFW_window_close( primary );
}

UTEST( Swapchain, RenderResizeRenderSecondary )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, 0 );
    RGFW_window* secondary = TestCreateWindow( "VRHI Secondary", 0, 0, 128, 128, 0 );
    ASSERT_TRUE( primary != nullptr && secondary != nullptr );

    void* primaryWindow; void* primaryDisplay;
    void* secondaryWindow; void* secondaryDisplay;
    TestGetNativeWindowHandles( primary, primaryWindow, primaryDisplay );
    TestGetNativeWindowHandles( secondary, secondaryWindow, secondaryDisplay );
    TestInitWindowed( primaryWindow, primaryDisplay, 128, 128 );

    vhSwapchainID sc = vhCreateSwapchain( secondaryWindow, secondaryDisplay, 128, 128 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );
    TestClearWindowBackbuffer( vhGetSwapchainBackbuffer( sc ), 128, 128 );
    EXPECT_TRUE( vhPresentSwapchain( sc ) );
    EXPECT_TRUE( vhFrame() );

    TestResizeWindow( secondary, secondaryDisplay, g_vhSwapchains[sc].surface, 192, 192 );
    vhResizeSwapchain( sc, 192, 192 );
    EXPECT_EQ( vhGetSwapchainSize( sc ), glm::uvec2( 192, 192 ) );

    for ( int i = 0; i < 3; ++i )
    {
        vhTexture backbuffer = vhGetSwapchainBackbuffer( sc );
        ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );
        TestClearWindowBackbuffer( backbuffer, 192, 192 );
        EXPECT_TRUE( vhPresentSwapchain( sc ) );
        EXPECT_TRUE( vhFrame() );
    }

    vhDestroySwapchain( sc );
    TestEnsureShutdown();
    RGFW_window_close( secondary );
    RGFW_window_close( primary );
}

UTEST( Swapchain, SemaphoreArraysCoverFrameSlots )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );
    if ( g_vhInit.useMetal ) UTEST_SKIP( "Requires Vulkan acquire semaphores" );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, RGFW_windowNoResize );
    RGFW_window* secondary = TestCreateWindow( "VRHI Secondary", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( primary != nullptr && secondary != nullptr );

    void* primaryWindow; void* primaryDisplay;
    void* secondaryWindow; void* secondaryDisplay;
    TestGetNativeWindowHandles( primary, primaryWindow, primaryDisplay );
    TestGetNativeWindowHandles( secondary, secondaryWindow, secondaryDisplay );
    TestInitWindowed( primaryWindow, primaryDisplay, 128, 128 );

    vhSwapchainID sc = vhCreateSwapchain( secondaryWindow, secondaryDisplay, 128, 128 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );
    EXPECT_GE( g_vhSwapchains[sc].acquireSemaphores.size(), ( size_t ) g_vhFramesInFlight );

    uint32_t slots = ( uint32_t ) g_vhSwapchains[sc].acquireSemaphores.size();
    for ( uint32_t i = 0; i < 2 * slots + 1; ++i )
    {
        EXPECT_TRUE( vhPresentSwapchain( sc ) );
        EXPECT_TRUE( vhFrame() );
    }

    for ( uint64_t inst : g_vhSwapchains[sc].acquireInstances )
        EXPECT_GT( inst, 0ull );

    vhDestroySwapchain( sc );
    TestEnsureShutdown();
    RGFW_window_close( secondary );
    RGFW_window_close( primary );
}

#if defined(__APPLE__)
UTEST( Window, MetalFrameWaitsForSlot )
{
    if ( !g_testInitDefaults.useMetal ) UTEST_SKIP( "Requires the Metal backend" );
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    auto fnCloseWindow = []( RGFW_window* window )
    {
        TestEnsureShutdown();
        RGFW_window_close( window );
    };
    std::unique_ptr< RGFW_window, decltype( fnCloseWindow ) > window(
        TestCreateWindow( "VRHI Frame Wait", 0, 0, 128, 128, 0 ), fnCloseWindow );
    ASSERT_TRUE( window != nullptr );

    void* nativeWindow;
    void* nativeDisplay;
    TestGetNativeWindowHandles( window.get(), nativeWindow, nativeDisplay );
    TestInitWindowed( nativeWindow, nativeDisplay, 128, 128 );
    ASSERT_NE( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    EXPECT_EQ( vhGetTextureInfo( vhGetBackbuffer() ).format, nvrhi::Format::BGRA8_UNORM );
    vhFinish();

    // With one frame slot, vhFrame must wait for the frame it just submitted.
    g_vhFramesInFlight = 1;
    std::promise< void > frameReturned;
    auto returned = frameReturned.get_future();
    vrhi_test::VhGpuGate gate( utest_result );
    ASSERT_TRUE( gate.Supported() );
    gate.WaitBefore();

    gate.StartProducer( [&]
    {
        returned.wait_for( std::chrono::milliseconds( 500 ) );
        gate.Release();
    } );

    const bool presented = vhFrame();
    gate.CaptureReader();
    const bool pending = gate.Pending();
    frameReturned.set_value();
    gate.JoinProducer();

    EXPECT_TRUE( presented );
    EXPECT_FALSE( pending );
}
#endif

UTEST( Swapchain, PrimaryResizeWithLiveSecondary )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, 0 );
    RGFW_window* secondary = TestCreateWindow( "VRHI Secondary", 0, 0, 128, 128, 0 );
    ASSERT_TRUE( primary != nullptr && secondary != nullptr );

    void* primaryWindow; void* primaryDisplay;
    void* secondaryWindow; void* secondaryDisplay;
    TestGetNativeWindowHandles( primary, primaryWindow, primaryDisplay );
    TestGetNativeWindowHandles( secondary, secondaryWindow, secondaryDisplay );
    TestInitWindowed( primaryWindow, primaryDisplay, 128, 128 );

    vhSwapchainID sc = vhCreateSwapchain( secondaryWindow, secondaryDisplay, 128, 128 );
    ASSERT_NE( sc, VRHI_INVALID_SWAPCHAIN );
    TestClearWindowBackbuffer( vhGetSwapchainBackbuffer( sc ), 128, 128 );
    EXPECT_TRUE( vhPresentSwapchain( sc ) );
    EXPECT_TRUE( vhFrame() );

    TestResizeWindow( primary, primaryDisplay, g_vhSwapchains[g_vhPrimarySwapchain].surface, 192, 192 );
    vhResize( 192, 192 );
    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 192, 192 ) );
    EXPECT_EQ( g_vhFrameInstances.size(), ( size_t ) g_vhFramesInFlight );

    for ( uint32_t i = 0; i < 2 * g_vhFramesInFlight + 1; ++i )
    {
        TestClearWindowBackbuffer( vhGetSwapchainBackbuffer( sc ), 128, 128 );
        EXPECT_TRUE( vhPresentSwapchain( sc ) );
        EXPECT_TRUE( vhFrame() );
    }

    vhDestroySwapchain( sc );
    TestEnsureShutdown();
    RGFW_window_close( secondary );
    RGFW_window_close( primary );
}

UTEST( Swapchain, ZeroSizeInitDefersBackbuffer )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( primary != nullptr );

    void* nativeWindow; void* nativeDisplay;
    TestGetNativeWindowHandles( primary, nativeWindow, nativeDisplay );
    TestInitWindowed( nativeWindow, nativeDisplay, 0, 0 );

    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 0, 0 ) );
    EXPECT_EQ( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    EXPECT_FALSE( vhFrame() );
    EXPECT_EQ( vhGetFrameNumber(), 0u );

    // The queries read the live surface without acquiring an image or advancing a frame.
    const bool hdr10 = vhIsHDR10Supported();
    const bool scrgb = vhIsScRGBSupported();
    EXPECT_EQ( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    EXPECT_FALSE( vhFrame() );
    EXPECT_EQ( vhGetFrameNumber(), 0u );

    if ( !g_vhInit.useMetal )
    {
        const vhSwapchain& sc = g_vhSwapchains[g_vhPrimarySwapchain];
        EXPECT_TRUE( sc.acquireSemaphores.empty() );
        uint32_t count = 0;
        ASSERT_EQ( vkGetPhysicalDeviceSurfaceFormatsKHR( g_vulkanPhysicalDevice, sc.surface, &count, nullptr ), VK_SUCCESS );
        std::vector< VkSurfaceFormatKHR > formats( count );
        vkGetPhysicalDeviceSurfaceFormatsKHR( g_vulkanPhysicalDevice, sc.surface, &count, formats.data() );
        bool enumeratedHDR10 = false;
        bool enumeratedScRGB = false;
        for ( const VkSurfaceFormatKHR& format : formats )
        {
            enumeratedHDR10 |= format.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && format.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
            enumeratedScRGB |= format.format == VK_FORMAT_R16G16B16A16_SFLOAT && format.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
        }
        EXPECT_EQ( hdr10, enumeratedHDR10 );
        EXPECT_EQ( scrgb, enumeratedScRGB );
    }

    // Request a supported mode, otherwise SDR; the first vhResize() creates the swapchain in it.
    g_vhInit.hdr10 = hdr10;
    g_vhInit.scrgb = !hdr10 && scrgb;
    const int hdrMode = g_vhInit.scrgb ? 2 : ( g_vhInit.hdr10 ? 1 : 0 );
    EXPECT_TRUE( vhResize( 128, 128 ) );
    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 128, 128 ) );
    EXPECT_EQ( g_vhSwapchains[g_vhPrimarySwapchain].hdrMode, hdrMode );
    if ( !g_vhInit.useMetal )
        EXPECT_EQ( g_vhSwapchains[g_vhPrimarySwapchain].colorSpace, hdrMode == 2 ? VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT : hdrMode == 1 ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR );
    vhTexture backbuffer = vhGetBackbuffer();
    ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );
    EXPECT_EQ( vhGetTextureInfo( backbuffer ).format, hdrMode == 2 ? nvrhi::Format::RGBA16_FLOAT : hdrMode == 1 ? nvrhi::Format::R10G10B10A2_UNORM : nvrhi::Format::BGRA8_UNORM );
    TestClearWindowBackbuffer( backbuffer, 128, 128 );
    EXPECT_TRUE( vhFrame() );
    EXPECT_EQ( vhGetFrameNumber(), 1u );

    TestEnsureShutdown();
    RGFW_window_close( primary );
}

UTEST( Swapchain, UnsupportedHDRRequestKeepsSDR )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( primary != nullptr );

    void* nativeWindow; void* nativeDisplay;
    TestGetNativeWindowHandles( primary, nativeWindow, nativeDisplay );
    TestInitWindowed( nativeWindow, nativeDisplay, 0, 0 );
    const bool requestScRGB = vhIsHDR10Supported();
    if ( requestScRGB && vhIsScRGBSupported() ) UTEST_SKIP( "Surface reports both HDR modes" );
    ASSERT_TRUE( vhResize( 128, 128 ) );

    // The unsupported mode is requested at the working SDR swapchain's own size.
    g_vhInit.scrgb = requestScRGB;
    g_vhInit.hdr10 = !requestScRGB;
    TestLogCapture logs;
    EXPECT_FALSE( vhResize( 128, 128 ) );
    vhFinish();
    EXPECT_EQ( logs.ErrorCount(), 1 );
    EXPECT_TRUE( logs.Contains( requestScRGB ? "scRGB" : "HDR10" ) );

    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 128, 128 ) );
    EXPECT_EQ( g_vhSwapchains[g_vhPrimarySwapchain].hdrMode, 0 );
    vhTexture backbuffer = vhGetBackbuffer();
    ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );
    EXPECT_EQ( vhGetTextureInfo( backbuffer ).format, nvrhi::Format::BGRA8_UNORM );
    TestClearWindowBackbuffer( backbuffer, 128, 128 );
    EXPECT_TRUE( vhFrame() );

    g_vhInit.scrgb = false;
    g_vhInit.hdr10 = false;
    EXPECT_TRUE( vhResize( 128, 128 ) );
    TestClearWindowBackbuffer( vhGetBackbuffer(), 128, 128 );
    EXPECT_TRUE( vhFrame() );

    TestEnsureShutdown();
    RGFW_window_close( primary );
}

UTEST( Swapchain, UnsupportedHDRInitRecoversOnResize )
{
    if ( const char* reason = TestWindowSkipReason() ) UTEST_SKIP( reason );

    RGFW_window* primary = TestCreateWindow( "VRHI Primary", 0, 0, 128, 128, RGFW_windowNoResize );
    ASSERT_TRUE( primary != nullptr );

    void* nativeWindow; void* nativeDisplay;
    TestGetNativeWindowHandles( primary, nativeWindow, nativeDisplay );
    TestInitWindowed( nativeWindow, nativeDisplay, 0, 0 );
    const bool requestScRGB = vhIsHDR10Supported();
    if ( requestScRGB && vhIsScRGBSupported() ) UTEST_SKIP( "Surface reports both HDR modes" );

    // A positive-size init with an unsupported request leaves a usable device without a swapchain.
    TestEnsureShutdown();
    g_vhInit = vhInitData{};
    g_vhInit.resolution = glm::ivec2( 128, 128 );
    g_vhInit.windowHandle = nativeWindow;
    g_vhInit.displayHandle = nativeDisplay;
    g_vhInit.headless = false;
    g_vhInit.useMetal = g_testInitDefaults.useMetal;
    g_vhInit.scrgb = requestScRGB;
    g_vhInit.hdr10 = !requestScRGB;
    TestLogCapture logs;
    vhInit( false );
    g_testInit = true;

    EXPECT_GE( logs.ErrorCount(), 1 );
    EXPECT_TRUE( logs.Contains( requestScRGB ? "scRGB" : "HDR10" ) );
    EXPECT_EQ( vhGetWindowSize(), glm::uvec2( 0, 0 ) );
    EXPECT_EQ( vhGetBackbuffer(), VRHI_INVALID_HANDLE );
    EXPECT_FALSE( vhFrame() );
    EXPECT_GT( g_vhFramesInFlight, 0 );
    EXPECT_EQ( g_vhFrameInstances.size(), ( size_t ) g_vhFramesInFlight );

    g_vhInit.scrgb = false;
    g_vhInit.hdr10 = false;
    EXPECT_TRUE( vhResize( 128, 128 ) );
    vhTexture backbuffer = vhGetBackbuffer();
    ASSERT_NE( backbuffer, VRHI_INVALID_HANDLE );
    EXPECT_EQ( vhGetTextureInfo( backbuffer ).format, nvrhi::Format::BGRA8_UNORM );
    TestClearWindowBackbuffer( backbuffer, 128, 128 );
    EXPECT_TRUE( vhFrame() );

    TestEnsureShutdown();
    RGFW_window_close( primary );
}
