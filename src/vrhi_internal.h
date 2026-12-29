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

#pragma once

// --------------------------------------------------------------------------
// Common Includes & Logic
// --------------------------------------------------------------------------

#if defined( VULKAN_H_ ) && !defined( VK_USE_PLATFORM_XLIB_KHR ) && !defined( VK_USE_PLATFORM_WAYLAND_KHR ) && !defined( VK_USE_PLATFORM_WIN32_KHR ) && !defined( VK_USE_PLATFORM_METAL_EXT )
    #error "VRHI requires vrhi_internal.h to be included before vrhi.h so the platform Vulkan surface is established before vulkan.h"
#endif

#if defined(_WIN32)
    #define VK_USE_PLATFORM_WIN32_KHR
#elif defined(__APPLE__)
    #define VK_USE_PLATFORM_METAL_EXT
#else
    #define VK_USE_PLATFORM_XLIB_KHR
    #define VK_USE_PLATFORM_WAYLAND_KHR
#endif

#ifdef VK_USE_PLATFORM_XLIB_KHR
    // We need to proactively include vulkan on Linux / mac and undefine the stupid common name macro defines from X11.
    #include <vulkan/vulkan.h>
    #ifdef None
        #undef None
    #endif
    #ifdef Always
        #undef Always
    #endif
    #ifdef TileShape
        #undef TileShape
    #endif
    #ifdef Success
        #undef Success
    #endif
    #ifdef Status
        #undef Status
    #endif
    #ifdef Bool
        #undef Bool
    #endif
#endif // #if VK_USE_PLATFORM_XLIB_KHR

#include <nvrhi/vulkan.h>
#include <nvrhi/metal.h>

#ifdef VK_USE_PLATFORM_WIN32_KHR
    #if !defined( WIN32_LEAN_AND_MEAN ) || !defined( NOMINMAX )
        #error "VRHI requires WIN32_LEAN_AND_MEAN and NOMINMAX to be defined before including windows.h"
    #endif
    #include <malloc.h>
    #include <windows.h>
    #include <vulkan/vulkan_win32.h>
#endif

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <set>
#include <unordered_set>
#include <unordered_map>
#include <map>
#include <algorithm>
#include <climits>
#include <string>
#include <mutex>
#include <functional>
#include <thread>
#include <atomic>
#include <vector>
#include <filesystem>
#include <concurrentqueue/blockingconcurrentqueue.h>

// Required by NVRHI Vulkan backend
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

#include "vrhi.h"

// Binding identities and shader slots, excluding uniform values.
constexpr uint64_t VRHI_DIRTY_RESOLVE_DOMAIN = ( VRHI_DIRTY_VERTEX_INDEX | VRHI_DIRTY_TEXTURE_SAMPLERS | VRHI_DIRTY_BUFFERS | VRHI_DIRTY_ACCEL_STRUCT | VRHI_DIRTY_DESCRIPTOR_TABLES | VRHI_DIRTY_PROGRAM );

// Conservative fallback for unclassified descriptor types.
constexpr uint64_t VRHI_DIRTY_DESCRIPTOR_DOMAIN = ( VRHI_DIRTY_RESOLVE_DOMAIN | VRHI_DIRTY_UNIFORMS | VRHI_DIRTY_CAMERA | VRHI_DIRTY_VIEWPORT | VRHI_DIRTY_WORLD | VRHI_DIRTY_CONSTANTS );

// Types referenced by VIDL_STORAGE-annotated commands; must be visible to vrhi_generated.h.
// Non-owning view into command-arena memory. Valid until the next arena rotation.
template< typename T >
struct vhArenaSpan
{
    T*       ptr   = nullptr;
    uint32_t count = 0;

    vhArenaSpan() = default;
    vhArenaSpan( T* p, uint32_t n ) : ptr( p ), count( n ) {}

    bool     empty() const { return count == 0; }
    uint32_t size()  const { return count; }
    T*       data()        { return ptr; }
    const T* data()  const { return ptr; }

    T&       operator[]( size_t i )       { return ptr[i]; }
    const T& operator[]( size_t i ) const { return ptr[i]; }

    T*       begin()       { return ptr; }
    T*       end()         { return count ? ptr + count : ptr; }
    const T* begin() const { return ptr; }
    const T* end()   const { return count ? ptr + count : ptr; }
};

// Distinct types so the VIDL Set{Constants,Uniforms} commands cannot be cross-assigned.
struct vhArenaConstantValue
{
    const char*      name;
    const glm::vec4* data;
    uint32_t         dataCount;
};

struct vhArenaUniformValue
{
    const char*      name;
    const glm::vec4* data;
    uint32_t         dataCount;
};

#include "vrhi_generated.h"
#include "vrhi_utils.h"

// --------------------------------------------------------------------------
// Internal Declarations
// --------------------------------------------------------------------------

// Triple buffering is the max we can support.
#define VRHI_MAX_FRAMES_INFLIGHT 3
#define VRHI_CBUF_ALIGN 256

// Source offset and size alignment the async readback copy path supports.
#define VRHI_READBACK_COPY_ALIGN 4

// Internal Vulkan State
extern VkInstance g_vulkanInstance;
extern VkPhysicalDevice g_vulkanPhysicalDevice;
extern VkDevice g_vulkanDevice;
extern nvrhi::vulkan::IDevice* g_vhVulkanDevice;
extern nvrhi::metal::IDevice* g_vhMetalDevice;
extern VkDebugUtilsMessengerEXT g_vulkanDebugMessenger;
extern uint32_t g_vulkanEnabledExtensionCount;
extern std::mutex g_nvRHIStateMutex;

// Queue Handles
extern VkQueue g_vulkanGraphicsQueue;
extern VkQueue g_vulkanComputeQueue;
extern VkQueue g_vulkanTransferQueue;

// Queue Families
extern uint32_t g_QueueFamilyGraphics;
extern uint32_t g_QueueFamilyCompute;
extern uint32_t g_QueueFamilyTransfer;

// Frame pacing (shared across all swapchains)
extern std::vector< uint64_t > g_vhFrameInstances;
extern uint32_t g_vhFrameIndex;
extern int g_vhFramesInFlight;
extern std::atomic< uint64_t > g_vhFrameCount;

// Pending Queue Sync (Protected by g_nvRHIStateMutex)
extern std::vector< VkSemaphore > g_vhPendingWaitSemaphores[3]; // Indexed by nvrhi::CommandQueue
extern std::vector< VkSemaphore > g_vhPendingSignalSemaphores[3];

// Resource State
extern vhAllocatorObjectFreeList g_vhTextureIDList;
extern std::unordered_map< vhTexture, bool > g_vhTextureIDValid;
extern std::mutex g_vhTextureIDListMutex;
extern vhAllocatorObjectFreeList g_vhBufferIDList;
extern std::unordered_map< vhBuffer, bool > g_vhBufferIDValid;
extern std::mutex g_vhBufferIDListMutex;
extern vhAllocatorObjectFreeList g_vhHeapIDList;
extern std::unordered_map< vhHeap, bool > g_vhHeapIDValid;
extern std::mutex g_vhHeapIDListMutex;

// Shader state
extern vhAllocatorObjectFreeList g_vhShaderIDList;
extern std::unordered_map< vhShader, bool > g_vhShaderIDValid;
extern std::mutex g_vhShaderIDListMutex;

extern vhAllocatorObjectFreeList g_vhDescriptorTableIDList;
extern std::unordered_map< vhDescriptorTable, bool > g_vhDescriptorTableIDValid;
extern std::mutex g_vhDescriptorTableIDListMutex;

// Raytracing state
extern vhAllocatorObjectFreeList g_vhAccelStructIDList;
extern std::unordered_map< vhAccelStruct, bool > g_vhAccelStructIDValid;
extern std::mutex g_vhAccelStructIDListMutex;
extern vhAllocatorObjectFreeList g_vhRTPipelineIDList;
extern std::unordered_map< vhRTPipeline, bool > g_vhRTPipelineIDValid;
extern std::mutex g_vhRTPipelineIDListMutex;
extern vhAllocatorObjectFreeList g_vhShaderTableIDList;
extern std::unordered_map< vhShaderTable, bool > g_vhShaderTableIDValid;
extern std::mutex g_vhShaderTableIDListMutex;

extern bool g_vhRayTracingEnabled;
extern bool g_vhMemoryBudgetEnabled;
extern bool g_vhNullMode;

#include <renderdoc_app.h>
extern RENDERDOC_API_1_7_0* g_vhRenderDoc;
extern int g_vhRenderDocVersion;
void vhEnableRenderDoc( pRENDERDOC_GetAPI getAPI );

// Command Queue
extern moodycamel::BlockingConcurrentQueue< void* > g_vhCmds;
extern std::atomic<bool> g_vhCmdsQuit;
extern std::thread g_vhCmdThread;
extern std::atomic<bool> g_vhCmdThreadReady;
// Backend-thread only (no mutex). Drained at end of Handle_vhFlushInternal.
extern std::vector< std::vector<uint8_t>* > g_vhMemList;
extern uint64_t g_vhCmdListTransferSizeHeuristic;

constexpr uint32_t VRHI_DRAW_COLOR_ACTION_MASK = VRHI_DRAW_DISCARD_COLOR_LOAD | VRHI_DRAW_CLEAR_COLOR_LOAD | VRHI_DRAW_DISCARD_COLOR_STORE;

inline bool vhValidDrawColorActions( uint32_t flags )
{
    constexpr uint32_t loadMask = VRHI_DRAW_DISCARD_COLOR_LOAD | VRHI_DRAW_CLEAR_COLOR_LOAD;
    return !( flags & ~VRHI_DRAW_COLOR_ACTION_MASK ) && ( flags & loadMask ) != loadMask;
}

// Backend State
class vhCmdBackendState;
extern vhCmdBackendState g_vhCmdBackendState;
void vhBackendInit();
void vhBackendShutdown();
void vhBackendThreadEntry( std::function<void()> initCallback );
vhTexInfo vhBackendQueryTextureInfo( vhTexture texture, std::vector< vhTextureMipInfo >* outMipInfo );
nvrhi::TextureHandle vhBackendQueryTextureHandle( vhTexture texture );
uint64_t vhBackendQueryBufferInfo( vhBuffer buffer, uint32_t* outStride, uint64_t* outFlags );
nvrhi::BufferHandle vhBackendQueryBufferHandle( vhBuffer buffer );
void vhBackendQueryShaderInfo( vhShader shader, glm::uvec3* outGroupSize, std::vector< vhShaderReflectionResource >* outResources, std::vector< vhPushConstantRange >* outPushConstants, std::vector< vhSpecConstant >* outSpecConstants );
nvrhi::ShaderHandle vhBackendQueryShaderHandle( vhShader shader );
bool vhBackendQueryState( vhStateId id, vhState& outState );
bool vhBackendQueryReadback( vhReadbackID id, vhMem& outData );
nvrhi::rt::AccelStructHandle vhBackendQueryAccelStructHandle( vhAccelStruct as );
nvrhi::DescriptorTableHandle vhBackendQueryDescriptorTableHandle( vhDescriptorTable table );
nvrhi::BindingLayoutHandle vhBackendQueryDescriptorTableLayoutHandle( vhDescriptorTable table );
uint32_t vhBackendQueryDescriptorTableCapacity( vhDescriptorTable table );
nvrhi::rt::PipelineHandle vhBackendQueryRTPipelineHandle( vhRTPipeline pipeline );
nvrhi::rt::ShaderTableHandle vhBackendQueryShaderTableHandle( vhShaderTable table );
glm::u64vec2 vhBackendQueryTextureMemoryRequirements( vhTexture texture );
bool vhBackendQueryHeapReady( vhHeap heap );
bool vhBackendQueryTextureMemoryBound( vhTexture texture );
glm::u64vec2 vhBackendAllocTextureMemory( vhHeap heap, uint64_t size, uint64_t alignment );
void vhBackendFreeTextureMemory( vhHeap heap, uint64_t offset );
glm::u64vec2 vhBackendQueryBufferMemoryRequirements( vhBuffer buffer );
glm::u64vec2 vhBackendQueryAccelStructMemoryRequirements( vhAccelStruct as );
vhResourceBreakdown vhBackendQueryStatsBreakdown();

// Dummy Resources
void vhInitDummyResources();
void vhShutdownDummyResources();
nvrhi::BindingSetItem vhGetDummyBindingItem( const nvrhi::BindingLayoutItem& layoutItem, nvrhi::Format expectedFormat = nvrhi::Format::UNKNOWN, nvrhi::TextureDimension expectedDim = nvrhi::TextureDimension::Texture2D );

void vhGetSubgroupSupport( const VkPhysicalDeviceSubgroupProperties& props, nvrhi::ShaderType& stages, uint32_t& operations );

// Internal query functions that assume g_nvRHIStateMutex is already held
bool vhQueryFeatureSupport_Internal( nvrhi::Feature feature, void* pInfo = nullptr, size_t infoSize = 0 );
nvrhi::FormatSupport vhQueryFormatSupport_Internal( nvrhi::Format format );

// Swapchain State
struct vhSwapchain
{
    vhSwapchainID           id              = VRHI_INVALID_SWAPCHAIN;
    VkSurfaceKHR            surface         = VK_NULL_HANDLE;
    VkSwapchainKHR          swapchain       = VK_NULL_HANDLE;
    std::vector< VkImage >              images;
    std::vector< VkImageView >          imageViews;
    std::vector< vhTexture >            textures;
    std::vector< nvrhi::TextureHandle > nvrhiHandles;
    std::vector< VkSemaphore >          acquireSemaphores;
    std::vector< uint64_t >             acquireInstances;
    std::vector< VkSemaphore >          presentSemaphores;
    uint32_t                            currentSwapchainIndex = 0;
    uint32_t                            acquireSemaphoreIndex = 0;
    glm::uvec2                          windowSize            = glm::uvec2( 0, 0 );
    vhTexture                           headlessBackbuffer    = VRHI_INVALID_HANDLE;
    nvrhi::TextureHandle                headlessBackbufferHandle;
    bool                                isHeadless            = false;
    bool                                isMinimized           = false;
    int                                 hdrMode               = 0; // Active: 0 SDR, 1 HDR10, 2 scRGB.
    VkColorSpaceKHR                     colorSpace            = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

    void*                               metalLayer            = nullptr; // Borrowed CAMetalLayer.
    void*                               metalDrawable         = nullptr; // Retained CAMetalDrawable.
    nvrhi::EventQueryHandle             metalFrameQueries[VRHI_MAX_FRAMES_INFLIGHT];
};

// Applies hdrMode; sc.hdrMode and the size are committed only on success.
bool vhSwapchainCreate_Internal( vhSwapchain& sc, int hdrMode, int width, int height );
void vhSwapchainDestroy_Internal( vhSwapchain& sc );
bool vhSwapchainPresentAndAcquire_Internal( vhSwapchain& sc, uint64_t& outInstance );
void vhSwapchainResizeHeadless_Internal( vhSwapchain& sc, int width, int height );
void vhSwapchainReleaseTexture( vhTexture texture );

void* vhGetMetalLayer( void* windowHandle, bool macOSWindowIsNSView );
bool vhSwapchainCreateMetal_Internal( vhSwapchain& sc, int hdrMode, int width, int height );
bool vhSwapchainPresentAndAcquireMetal_Internal( vhSwapchain& sc, uint64_t& outInstance, nvrhi::EventQueryHandle* frameQuery = nullptr );
void vhSwapchainDestroyMetal_Internal( vhSwapchain& sc );
bool vhSwapchainSupportsHDRMetal_Internal( vhSwapchain& sc, int hdrMode );

extern std::unordered_map< vhSwapchainID, vhSwapchain > g_vhSwapchains;
extern vhSwapchainID g_vhPrimarySwapchain;
extern vhSwapchainID g_vhNextSwapchainID;


// Logging helper
void vhLog( bool error, const char* fmt, ... );
#define VRHI_LOG( fmt, ... ) vhLog( false, fmt, ##__VA_ARGS__ )
#define VRHI_ERR( fmt, ... ) vhLog( true, fmt, ##__VA_ARGS__ )

// Inlined so the no-callback hot path is a single load + branch.
inline void vhProfile( const char* name, bool begin )
{
    if ( g_vhInit.fnProfileCallback ) g_vhInit.fnProfileCallback( name, begin );
}

struct vhProfileScope
{
    const char* name;
    vhProfileScope( const char* name_ ) : name( name_ ) { vhProfile( name, true ); }
    ~vhProfileScope() { vhProfile( name, false ); }
};

#define VRHI_PROFILE_SCOPE( name ) vhProfileScope _vh_profile_scope( name )
#if defined(_MSC_VER)
#define VRHI_PROFILE_FUNCTION() VRHI_PROFILE_SCOPE( __FUNCTION__ )
#else
#define VRHI_PROFILE_FUNCTION() VRHI_PROFILE_SCOPE( __func__ )
#endif

class vhCommandArena
{
    static constexpr int kNumBuffers = 3;
    static constexpr size_t kBufferSize = 4 * 1024 * 1024;
    static constexpr size_t kBufferAlignment = 64;

    struct Buffer
    {
        uint8_t* memory = nullptr;
        std::atomic< size_t > offset = 0;
    };

    Buffer m_buffers[kNumBuffers];
    std::atomic< int > m_writeIndex = 0;
    bool m_initialised = false;

    // m_mutex only protects Init/Shutdown and the overflow vectors.
    // Allocate fast path is lock-free via atomic offset bump.
    mutable std::mutex m_mutex;

    // Overflow malloc'd commands. Freed one cycle later (after the backend has consumed them).
    std::vector< void* > m_overflowAllocations;
    std::vector< void* > m_overflowAllocationsRecycle;

    static void* AllocAligned( size_t size, size_t alignment )
    {
        alignment = std::max( alignment, alignof( std::max_align_t ) );

#if defined( _WIN32 )
        return _aligned_malloc( size, alignment );
#else
        void* mem = nullptr;
        if ( posix_memalign( &mem, alignment, size ) != 0 ) return nullptr;
        return mem;
#endif
    }

    static void FreeAligned( void* memory )
    {
#if defined( _WIN32 )
        _aligned_free( memory );
#else
        free( memory );
#endif
    }

public:
    void Init()
    {
        std::lock_guard< std::mutex > lock( m_mutex );
        if ( m_initialised ) return;

        for ( int i = 0; i < kNumBuffers; i++ )
        {
            m_buffers[i].memory = static_cast< uint8_t* >( AllocAligned( kBufferSize, kBufferAlignment ) );
            assert( m_buffers[i].memory );
            m_buffers[i].offset.store( 0, std::memory_order_relaxed );
        }
        m_writeIndex.store( 0, std::memory_order_relaxed );
        m_initialised = true;
    }

    void Shutdown()
    {
        std::lock_guard< std::mutex > lock( m_mutex );
        if ( !m_initialised ) return;

        m_initialised = false;
        for ( int i = 0; i < kNumBuffers; i++ )
        {
            FreeAligned( m_buffers[i].memory );
            m_buffers[i].memory = nullptr;
            m_buffers[i].offset.store( 0, std::memory_order_relaxed );
        }
        for ( void* p : m_overflowAllocations ) FreeAligned( p );
        for ( void* p : m_overflowAllocationsRecycle ) FreeAligned( p );
        m_overflowAllocations.clear();
        m_overflowAllocationsRecycle.clear();
        m_writeIndex.store( 0, std::memory_order_relaxed );
    }

    void* Allocate( size_t size, size_t alignment )
    {
        if ( !m_initialised ) return nullptr;

        const int idx = m_writeIndex.load( std::memory_order_acquire );
        Buffer& current = m_buffers[idx];
        if ( !current.memory ) return nullptr;

        const size_t alignMask = alignment - 1;
        size_t prev = current.offset.load( std::memory_order_relaxed );
        for (;;)
        {
            const size_t alignedOffset = ( prev + alignMask ) & ~alignMask;
            const size_t newOffset = alignedOffset + size;
            if ( newOffset > kBufferSize ) break;
            if ( current.offset.compare_exchange_weak( prev, newOffset, std::memory_order_relaxed, std::memory_order_relaxed ) )
                return current.memory + alignedOffset;
        }

        // Overflow: take the lock only to track the malloc'd block for later free.
        g_vhPerf.arenaOverflows.fetch_add( 1, std::memory_order_relaxed );
        g_vhPerf.arenaMallocBytes.fetch_add( size, std::memory_order_relaxed );
        void* mem = AllocAligned( size, alignment );
        {
            std::lock_guard< std::mutex > lock( m_mutex );
            m_overflowAllocations.push_back( mem );
        }
        return mem;
    }

    void Rotate()
    {
        // Defer overflow frees by one cycle so commands enqueued this cycle remain valid for the backend.
        std::vector< void* > toFree;
        {
            std::lock_guard< std::mutex > lock( m_mutex );
            if ( !m_initialised ) return;

            const int idx = m_writeIndex.load( std::memory_order_relaxed );
            const int oldIndex = ( idx + 1 ) % kNumBuffers;
            m_buffers[oldIndex].offset.store( 0, std::memory_order_relaxed );
            m_writeIndex.store( ( idx + 1 ) % kNumBuffers, std::memory_order_release );

            toFree.swap( m_overflowAllocationsRecycle );
            m_overflowAllocationsRecycle.swap( m_overflowAllocations );
        }
        for ( void* p : toFree ) FreeAligned( p );
    }
};

extern vhCommandArena g_vhCmdArena;

template< typename T, typename... Args >
T* vhCmdAlloc( Args&&... args )
{
    void* mem = g_vhCmdArena.Allocate( sizeof( T ), alignof( T ) );
    assert( mem );
    return new ( mem ) T( std::forward<Args>( args )... );
}

template< typename T >
void vhCmdRelease( T* cmd )
{
    if ( cmd ) cmd->~T();
}

inline size_t vhArenaAlignUp( size_t off, size_t a ) { return ( off + a - 1 ) & ~( a - 1 ); }

template< typename T >
vhArenaSpan< T > vhArenaCopySpan( const std::vector< T >& src )
{
    static_assert( std::is_trivially_copyable_v< T >, "vhArenaCopySpan: T must be trivially copyable" );
    const uint32_t n = ( uint32_t ) src.size();
    if ( !n ) return {};
    void* mem = g_vhCmdArena.Allocate( ( size_t ) n * sizeof( T ), alignof( T ) );
    assert( mem );
    memcpy( mem, src.data(), ( size_t ) n * sizeof( T ) );
    return vhArenaSpan< T >( ( T* ) mem, n );
}

// Copies a string into the command arena, or returns nullptr for a null input.
inline const char* vhArenaCopyString( const char* src )
{
    if ( !src ) return nullptr;
    const size_t len = strlen( src ) + 1;
    void* mem = g_vhCmdArena.Allocate( len, 1 );
    assert( mem );
    memcpy( mem, src, len );
    return ( const char* ) mem;
}

template< typename T, typename U >
void vhAssignFromSpan( std::vector< T >& dst, const vhArenaSpan< U >& src )
{
    if ( src.count == 0 )
    {
        dst.clear();
        return;
    }
    dst.assign( src.ptr, src.ptr + src.count );
}

// Pack {CmdT header}{mat4 * n} into one arena chunk; cmd's span field points at the tail.
template< typename CmdT >
CmdT* vhCmdAllocMat4Span( vhStateId id, const std::vector< glm::mat4 >& matrices )
{
    const uint32_t n = ( uint32_t ) matrices.size();
    const size_t headerEnd = vhArenaAlignUp( sizeof( CmdT ), alignof( glm::mat4 ) );
    const size_t totalBytes = headerEnd + ( size_t ) n * sizeof( glm::mat4 );
    const size_t maxAlign = std::max( alignof( CmdT ), alignof( glm::mat4 ) );

    void* mem = g_vhCmdArena.Allocate( totalBytes, maxAlign );
    assert( mem );

    glm::mat4* dataPtr = n ? ( glm::mat4* ) ( ( char* ) mem + headerEnd ) : nullptr;
    if ( n ) memcpy( dataPtr, matrices.data(), ( size_t ) n * sizeof( glm::mat4 ) );

    return new ( mem ) CmdT( id, vhArenaSpan< glm::mat4 >( dataPtr, n ) );
}

// Pack {CmdT header}{ArenaValueT * n}{vec4 * sum-of-data-counts} into one arena chunk.
template< typename CmdT, typename ArenaValueT, typename SrcValueT >
CmdT* vhCmdAllocNamedVec4Span( vhStateId id, const std::vector< SrcValueT >& src )
{
    const uint32_t n = ( uint32_t ) src.size();
    uint32_t totalDataCount = 0;
    for ( const auto& v : src ) totalDataCount += ( uint32_t ) v.data.size();

    const size_t valuesOff = vhArenaAlignUp( sizeof( CmdT ), alignof( ArenaValueT ) );
    const size_t dataOff = vhArenaAlignUp( valuesOff + ( size_t ) n * sizeof( ArenaValueT ), alignof( glm::vec4 ) );
    const size_t totalBytes = dataOff + ( size_t ) totalDataCount * sizeof( glm::vec4 );
    const size_t maxAlign = std::max( { alignof( CmdT ), alignof( ArenaValueT ), alignof( glm::vec4 ) } );

    void* mem = g_vhCmdArena.Allocate( totalBytes, maxAlign );
    assert( mem );

    ArenaValueT* values = n ? ( ArenaValueT* ) ( ( char* ) mem + valuesOff ) : nullptr;
    glm::vec4*   dataBuf = totalDataCount ? ( glm::vec4* ) ( ( char* ) mem + dataOff ) : nullptr;

    uint32_t cursor = 0;
    for ( uint32_t i = 0; i < n; i++ )
    {
        const auto& s = src[i];
        const uint32_t dn = ( uint32_t ) s.data.size();
        values[i].name      = s.name;
        values[i].data      = dn ? dataBuf + cursor : nullptr;
        values[i].dataCount = dn;
        if ( dn ) memcpy( dataBuf + cursor, s.data.data(), ( size_t ) dn * sizeof( glm::vec4 ) );
        cursor += dn;
    }

    return new ( mem ) CmdT( id, vhArenaSpan< ArenaValueT >( values, n ) );
}

void vhCmdEnqueue( void* cmd, bool wait = true );
void vhCmdListFlushAll();
void vhCmdListFlushTransferIfNeeded();

// Heap Management
vhHeap vhAllocHeap();
bool vhCreateHeap( vhHeap heap, uint64_t size, const char* name );
void vhDestroyHeap( vhHeap heap );
bool vhIsHeapReady( vhHeap heap );
void vhBindTextureMemory( vhTexture texture, vhHeap heap, uint64_t offset );
bool vhIsTextureMemoryBound( vhTexture texture );
void vhActivateTextureAliases( const std::vector< vhTextureAlias >& aliases );
glm::u64vec2 vhGetTextureMemoryRequirements( vhTexture texture );
glm::u64vec2 vhHeapAlloc( vhHeap heap, uint64_t size, uint64_t alignment );
void vhHeapFree( vhHeap heap, uint64_t offset );
glm::u64vec2 vhAllocBindTextureMemory( vhTexture texture, vhHeap heap );

// Timer scopes on the graphics list. Protected by g_nvRHIStateMutex.
struct vhTimerQuery;
struct vhTimerScope
{
    vhTimerQuery* query;
    uint32_t index;
    bool ended = false;
};
extern std::vector< vhTimerScope > g_vhTimerScopes;
// Begin and end return true if native profiling cleared the command list state.
bool vhBeginTimerQuery_DeviceStateLocked( vhTimerID timerID, bool pipelineStatistics );
bool vhEndTimerQuery_DeviceStateLocked( vhTimerID timerID );
void vhResumeTimers_DeviceStateLocked( nvrhi::ICommandList* cmdlist );
void vhSuspendTimers_DeviceStateLocked( nvrhi::ICommandList* cmdlist );
void vhSubmitTimers_DeviceStateLocked( uint64_t instance );

// Command Lists
extern nvrhi::CommandListHandle g_vhCmdLists[( uint64_t ) nvrhi::CommandQueue::Count];
extern bool g_vhCmdListOpen[( uint64_t ) nvrhi::CommandQueue::Count];
extern bool g_vhCmdQueueSubmitted[( uint64_t ) nvrhi::CommandQueue::Count];
extern std::vector< nvrhi::ResourceHandle > g_vhMetalPendingPins; // Protected by g_nvRHIStateMutex.
nvrhi::CommandListHandle vhCmdListGet( nvrhi::CommandQueue type = nvrhi::CommandQueue::Graphics );
nvrhi::CommandListHandle vhCmdListGet_DeviceStateLocked( nvrhi::CommandQueue type = nvrhi::CommandQueue::Graphics );
bool vhCmdListAnyOpen_DeviceStateLocked();
uint64_t vhCmdListFlush( nvrhi::CommandQueue type = nvrhi::CommandQueue::Graphics ); // This will automatically flush the dependent queues.
uint64_t vhCmdListFlush_DeviceStateLocked( nvrhi::CommandQueue type = nvrhi::CommandQueue::Graphics );
// Shutdown only. Lock g_nvRHIStateMutex; backend thread must be joined first.
void vhCmdListReleaseAll_DeviceStateLocked();

struct vhVertexLayoutDef
{
    nvrhi::Format format = nvrhi::Format::UNKNOWN;
    int location = 0;
    int offset = 0;
    bool isInstanced = false;
};
const std::vector< vhVertexLayoutDef >* vhBackendQueryBufferLayout( vhBuffer buffer );
nvrhi::VertexAttributeDesc vhTranslateVertexAttribute( const vhVertexLayoutDef& def, uint32_t bufferIndex );
bool vhParseVertexLayoutInternal( const vhVertexLayout& layout, std::vector< vhVertexLayoutDef >& outDefs );
int vhVertexLayoutDefSize( const vhVertexLayoutDef& def );
int vhVertexLayoutDefSize( const std::vector< vhVertexLayoutDef >& def );
int64_t vhGetRegionDataSize( const vhFormatInfo& info, glm::ivec3 extent, int mipLevel = 0 );
bool vhVerifyRegionInTexture( const vhFormatInfo& fmt, glm::ivec3 mipDimensions, glm::ivec3 offset, glm::ivec3 extent, const char* debugName );
bool vhVerifyTextureSamples( const nvrhi::TextureDesc& desc, const vhMem* data );
bool vhVerifyTextureMemoryBinding( const nvrhi::TextureDesc& desc, glm::u64vec2 requirements, uint64_t offset, uint64_t capacity );
bool vhVerifyTextureMemoryOverlap( const nvrhi::TextureDesc& desc, glm::u64vec2 range, const nvrhi::TextureDesc& otherDesc, glm::u64vec2 otherRange );
bool vhVerifyTextureAliasState( const nvrhi::TextureDesc& desc, nvrhi::ResourceStates state );
bool vhVerifyReadbackTexture( const nvrhi::TextureDesc& desc, const std::vector< vhTextureMipInfo >& mipInfo, int mip, int layer, glm::ivec2 offset, glm::ivec2 extent, const char* debugName );
bool vhVerifyReadbackBuffer( const nvrhi::BufferDesc& desc, uint64_t offset, uint64_t size, uint64_t& outSize, const char* debugName );
bool vhBindTextureMemory_DeviceStateLocked( nvrhi::ITexture* texture, nvrhi::IHeap* heap, uint64_t offset );
void vhActivateTextureAlias_DeviceStateLocked( nvrhi::ICommandList* cmdList, nvrhi::ITexture* texture, nvrhi::ResourceStates state );
void vhReleaseTextureIDs( const std::vector< vhTexture >& textures );

nvrhi::SamplerDesc vhGetSamplerDesc( uint64_t samplerFlags );
nvrhi::SamplerHandle vhGetSamplerHandle( uint64_t samplerFlags );
void vhSamplerCacheShutdown();
nvrhi::ComputePipelineHandle vhPSOCacheGet( const nvrhi::ComputePipelineDesc& desc );
nvrhi::GraphicsPipelineHandle vhPSOCacheGet( const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& fbInfo );
void vhBindingSetCacheClear();
void vhBindingSetCacheClear_DeviceStateLocked();
nvrhi::BindingSetHandle vhGetBindingSet( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout );
nvrhi::FramebufferHandle vhFBOCacheGet( const nvrhi::FramebufferDesc& desc );
void vhFBOCacheInvalidateTexture( nvrhi::ITexture* texture );
void vhFBOCacheReset();

struct vhTransientBuffer
{
    int64_t size = 0;
    nvrhi::BufferHandle handle[VRHI_MAX_FRAMES_INFLIGHT];
    uint32_t frameIdx = 0;
    int64_t offset = 0;
    int64_t flushedEnd = 0;
    int64_t flushAlignment = VRHI_CBUF_ALIGN;
    uint8_t* mapped[VRHI_MAX_FRAMES_INFLIGHT] = {};
    bool ready[VRHI_MAX_FRAMES_INFLIGHT] = {};
    nvrhi::EventQueryHandle fence[VRHI_MAX_FRAMES_INFLIGHT][( uint32_t ) nvrhi::CommandQueue::Count];

    void Reset();
    int64_t Alloc( int64_t bytes );
    void Step();
    void Init_DeviceStateLocked( const nvrhi::BufferDesc& desc );
    uint8_t* Map_DeviceStateLocked();
    bool Flush_DeviceStateLocked();
    void Shutdown_DeviceStateLocked();
    int64_t Write( const void* data, size_t bytes );
};

struct vhGlobalUniform
{
    glm::vec4 u_viewRect;
    glm::vec4 u_viewTexel;
    glm::mat4 u_view;
    glm::mat4 u_invView;
    glm::mat4 u_proj;
    glm::mat4 u_invProj;
    glm::mat4 u_viewProj;
    glm::mat4 u_invViewProj;
    glm::vec4 u_alphaRef4;
    glm::vec4 u_global[21];
};
static_assert( sizeof( vhGlobalUniform ) < 16384, "vhGlobalUniform must be smaller than 16KB" );
static_assert( sizeof( vhGlobalUniform ) == 768, "vhGlobalUniform packing mismatch" );

struct vhWorldUniform
{
    glm::mat4 u_world[4];
    glm::mat4 u_worldView;
    glm::mat4 u_worldViewProj;
    glm::vec4 _pad[8];
};
static_assert( sizeof( vhWorldUniform ) < 16384, "vhWorldUniform must be smaller than 16KB" );
static_assert( sizeof( vhWorldUniform ) == 512, "vhWorldUniform packing mismatch" );

bool vhReflectSpirv(
    const std::vector< uint32_t >& spirvBlob,
    nvrhi::BindingLayoutDesc& outDesc,
    std::vector< vhShaderReflectionResource >& outResources,
    glm::uvec3& outGroupSize,
    std::vector< vhPushConstantRange >& outPushConstants,
    std::vector< vhVertexLayoutDef >* outInputLayout = nullptr
);

uint32_t vhPatchSpirvDescriptorSet( std::vector< uint32_t >& spirv, uint32_t sourceSet, uint32_t targetSet );
uint32_t vhPatchSpirvDescriptorSet0( std::vector< uint32_t >& spirv, uint32_t targetSet );

void vhPackUserGlobals(
    const std::vector< vhState::UniformBufferValue >& uniforms,
    const std::vector< vhReflectionMember >& members,
    uint8_t* outData,
    uint64_t dataSize
);

struct vhUniformPackingSchema
{
    std::vector< std::string > names;
    std::vector< bool > named;
    std::unordered_map< const std::vector< vhReflectionMember >*, std::vector< uint32_t > > plans;
};
using vhUniformPackingSchemas = std::unordered_map< const vhState::UniformBufferValue*, vhUniformPackingSchema >;
void vhAssignUniformPacking( std::vector< vhState::UniformBufferValue >& dst, const vhArenaSpan< vhArenaUniformValue >& src, vhUniformPackingSchemas& schemas );
void vhPackUserGlobalsPlanned( const std::vector< vhState::UniformBufferValue >& uniforms, const std::vector< vhReflectionMember >& members, uint8_t* outData, uint64_t dataSize, vhUniformPackingSchemas& schemas );

const char* vhResourceTypeToString( nvrhi::ResourceType type );

struct vhDescriptorRetireEntry
{
    uint32_t index = 0;
    vhTexture fallback = VRHI_INVALID_HANDLE;
    vhTexture ownedTexture = VRHI_INVALID_HANDLE;
    nvrhi::Format format = nvrhi::Format::UNKNOWN;
    nvrhi::TextureSubresourceSet subresources = nvrhi::AllSubresources;
};

struct vhDescriptorRetireCohort
{
    nvrhi::EventQueryHandle graphicsQuery;
    nvrhi::EventQueryHandle computeQuery;
    std::vector< vhDescriptorRetireEntry > entries;
};

struct vhDescriptorRetireQueue
{
    std::vector< vhDescriptorRetireCohort > pending;
    std::vector< nvrhi::EventQueryHandle > queryPool;

    bool Empty() const { return pending.empty(); }
    size_t CohortCount() const { return pending.size(); }

    void Push_DeviceStateLocked( std::vector< vhDescriptorRetireEntry >&& entries );
    uint32_t Poll_DeviceStateLocked( std::vector< vhDescriptorRetireEntry >& outCompleted );
    void Drain_DeviceStateLocked( std::vector< vhDescriptorRetireEntry >& outCompleted );
    void Discard_DeviceStateLocked( std::vector< vhTexture >& outOwnedTextures );
};

void vhDescriptorTableResize_DeviceStateLocked(
    nvrhi::IDescriptorTable* handle,
    const nvrhi::BindlessLayoutDesc& desc,
    uint32_t& capacity,
    std::map< std::pair< nvrhi::ResourceType, uint32_t >, nvrhi::ResourceHandle >& metalSlotResources,
    uint32_t newSize,
    bool keepContents
);
bool vhDescriptorTableWrite_DeviceStateLocked(
    vhDescriptorTable table,
    nvrhi::IDescriptorTable* handle,
    const nvrhi::BindlessLayoutDesc& desc,
    std::map< std::pair< nvrhi::ResourceType, uint32_t >, nvrhi::ResourceHandle >& metalSlotResources,
    bool isBuffer,
    const nvrhi::BindingSetItem& item
);

bool vhShaderValidateBinding( const vhShaderReflectionResource& reflection, const nvrhi::BindingLayoutItem& binding, bool logError );
bool vhDebugLayoutDiffCheck( const nvrhi::BindingLayoutVector& layouts, const nvrhi::BindingSetVector& bindings );
uint64_t vhHashGraphicsPipeline( const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& fbInfo );
uint64_t vhHashComputePipeline( const nvrhi::ComputePipelineDesc& desc );
uint64_t vhHashBindingLayout( const nvrhi::BindingLayoutDesc& desc );
uint64_t vhHashBindingSet( const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout );
uint64_t vhHashShaderDebugName( nvrhi::ShaderHandle shader );
uint64_t vhHashShaderSPIRV( const std::vector< uint32_t >& spirv );
uint64_t vhHashInputLayout( nvrhi::InputLayoutHandle layout );
uint64_t vhHashVertexAttributeDesc( int location, const nvrhi::VertexAttributeDesc& attr, uint64_t h );
uint64_t vhHashSamplerDesc( const nvrhi::SamplerDesc& desc );
uint64_t vhHashGlobalUniform( const vhGlobalUniform& u );
uint64_t vhHashWorldUniform( const vhWorldUniform& u );
uint64_t vhHashReflectionMembers( const std::vector< vhReflectionMember >& members );
uint64_t vhHashFrameBuffer( const nvrhi::FramebufferDesc& desc );
bool vhBindingsEqual( const std::vector< vhState::TextureBinding >& current, const vhArenaSpan< vhState::TextureBinding >& incoming );
bool vhBindingsEqual( const std::vector< vhState::SamplerDefinition >& current, const vhArenaSpan< vhState::SamplerDefinition >& incoming );
bool vhBindingsEqual( const std::vector< vhState::BufferBinding >& current, const vhArenaSpan< vhState::BufferBinding >& incoming );
bool vhBindingsEqual( const std::vector< vhState::AccelStructBinding >& current, const vhArenaSpan< vhState::AccelStructBinding >& incoming );
void vhWriteStateToGlobalUniform( const vhState& state, vhGlobalUniform& out );
void vhWriteStateToWorldUniform( const vhState& state, vhWorldUniform& out );
nvrhi::PrimitiveType vhTranslatePrimitiveType( uint64_t stateFlags );
nvrhi::BlendState vhTranslateBlendState( uint64_t stateFlags, uint64_t blendTargets = UINT64_MAX );
nvrhi::DepthStencilState vhTranslateDepthStencilState( uint64_t stateFlags, uint64_t stencilState );
nvrhi::RasterState vhTranslateRasterState( uint64_t stateFlags );
nvrhi::VariableShadingRate vhTranslateShadingRate( uint32_t rate );
nvrhi::ShadingRateCombiner vhTranslateShadingRateCombiner( uint32_t combiner );
void vhSetPushConstant_DeviceStateLocked( nvrhi::CommandListHandle cmdList, const vhState& state, size_t pipelineSizeBytes = 0 );
size_t vhPushConstantSize( const std::vector< vhPushConstantRange >& ranges );

// Calls fn(paddedSrc) where paddedSrc has at least 3 readable bytes past the data tail.
// NVRHI rounds source read sizes up to 4 bytes; the padding ensures the over-read doesn't fault.
template < typename Fn >
inline void vhWithPaddedBuffer4( const void* src, size_t size, Fn&& fn )
{
    const size_t paddedSize = ( size + 3 ) & ~size_t( 3 );
    if ( paddedSize == size )
    {
        fn( src );
        return;
    }
    constexpr size_t stackCapacity = 256;
    uint8_t stackBuf[ stackCapacity ];
    uint8_t* heapBuf = ( paddedSize > stackCapacity ) ? new uint8_t[ paddedSize ] : nullptr;
    uint8_t* dst = heapBuf ? heapBuf : stackBuf;
    memcpy( dst, src, size );
    memset( dst + size, 0, paddedSize - size );
    fn( ( const void* ) dst );
    delete[] heapBuf;
}
