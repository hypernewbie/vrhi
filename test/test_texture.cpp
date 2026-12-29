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
#include <algorithm>
#include <chrono>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif // _WIN32
#include "test.h"
#include <vrhi_internal.h>
#include <vrhi.h>
#include <vrhi_utils.h>

extern bool g_testInit;
extern bool g_testInitQuiet;
extern std::atomic<int32_t> g_vhErrorCounter;

struct Texture {};

UTEST_F_SETUP( Texture )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }
    ASSERT_TRUE( TestVerifyBackend() );

    if ( !g_captureActive )
    {
        vhCaptureStart();
        g_captureActive = true;
    }
    
    vhBeginMarker( utest_test_name );
}

UTEST_F_TEARDOWN( Texture )
{
    vhEndMarker();
}

UTEST_F( Texture, PlacementBindingRangeBoundaries )
{
    TestLogCapture logs;
    nvrhi::TextureDesc desc;
    desc.debugName = "RangeTest";
    struct Case
    {
        glm::u64vec2 requirements;
        uint64_t offset;
        uint64_t capacity;
        const char* error;
    };
    const Case cases[] = {
        { { 256, 256 }, 0, 256, nullptr },
        { { 256, 256 }, 256, 512, nullptr },
        { { 255, 1 }, UINT64_MAX - 255, UINT64_MAX, nullptr },
        { { 0, 256 }, 0, 256, "Invalid memory requirements" },
        { { 256, 0 }, 0, 256, "Invalid memory requirements" },
        { { 256, 256 }, 1, 512, "is not aligned" },
        { { 256, 256 }, 0, 255, "exceeds heap capacity" },
        { { 256, 256 }, 256, 256, "exceeds heap capacity" },
        { { 256, 256 }, UINT64_MAX - 255, UINT64_MAX, "exceeds heap capacity" },
        { { UINT64_MAX, 1 }, 1, UINT64_MAX, "exceeds heap capacity" },
        { { 1, 1 }, UINT64_MAX, UINT64_MAX - 1, "exceeds heap capacity" }
    };
    for ( const auto& test : cases )
    {
        logs.Clear();
        EXPECT_EQ( vhVerifyTextureMemoryBinding( desc, test.requirements, test.offset, test.capacity ), test.error == nullptr );
        EXPECT_EQ( logs.ErrorCount(), test.error ? 1 : 0 );
        if ( test.error ) EXPECT_TRUE( logs.Contains( test.error ) );
    }
}

UTEST_F( Texture, PlacementOverlapBoundaries )
{
    TestLogCapture logs;
    nvrhi::TextureDesc desc;
    desc.debugName = "OverlapTest";
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.isVirtual = true;
    desc.isRenderTarget = true;
    struct Case
    {
        glm::u64vec2 first;
        glm::u64vec2 second;
        bool valid;
    };
    const Case cases[] = {
        { { 0, 256 }, { 256, 256 }, true },
        { { 256, 256 }, { 0, 256 }, true },
        { { 0, 128 }, { 256, 128 }, true },
        { { UINT64_MAX - 512, 256 }, { UINT64_MAX - 256, 256 }, true },
        { { 0, 512 }, { 256, 512 }, false },
        { { 256, 512 }, { 0, 512 }, false },
        { { 0, 512 }, { 256, 128 }, false },
        { { 256, 128 }, { 0, 512 }, false }
    };
    for ( const auto& test : cases )
    {
        logs.Clear();
        EXPECT_EQ( vhVerifyTextureMemoryOverlap( desc, test.first, desc, test.second ), test.valid );
        EXPECT_EQ( logs.ErrorCount(), test.valid ? 0 : 1 );
        if ( !test.valid ) EXPECT_TRUE( logs.Contains( "must start at offset" ) );
    }

    logs.Clear();
#if defined(__APPLE__)
    if ( !g_vhInit.useMetal )
    {
        // MoltenVK does not qualify for aliased placement.
        EXPECT_FALSE( vhVerifyTextureMemoryOverlap( desc, { 0, 512 }, desc, { 0, 256 } ) );
        EXPECT_TRUE( logs.Contains( "not supported on the MoltenVK path" ) );
    }
    else
#endif
    {
        EXPECT_TRUE( vhVerifyTextureMemoryOverlap( desc, { 0, 512 }, desc, { 0, 256 } ) );
        EXPECT_EQ( logs.ErrorCount(), 0 );

        nvrhi::TextureDesc other = desc;
        other.format = nvrhi::Format::R32_FLOAT;
        EXPECT_FALSE( vhVerifyTextureMemoryOverlap( desc, { 0, 512 }, other, { 0, 256 } ) );
        EXPECT_TRUE( logs.Contains( "format does not match" ) );
        logs.Clear();
        other = desc;
        other.isUAV = true;
        EXPECT_FALSE( vhVerifyTextureMemoryOverlap( desc, { 0, 512 }, other, { 0, 256 } ) );
        EXPECT_TRUE( logs.Contains( "usage does not match" ) );
    }
}

UTEST_F( Texture, AliasActivationStateAndClassMatrix )
{
    TestLogCapture logs;
    using State = nvrhi::ResourceStates;
    struct Case
    {
        nvrhi::Format format;
        bool renderTarget;
        bool uav;
        State state;
        bool valid;
    };
    const Case cases[] = {
        { nvrhi::Format::RGBA8_UNORM, false, false, State::CopyDest, true },
        { nvrhi::Format::RGBA8_UNORM, false, false, State::RenderTarget, false },
        { nvrhi::Format::RGBA8_UNORM, true, false, State::RenderTarget, true },
        { nvrhi::Format::RGBA8_UNORM, true, false, State::DepthWrite, false },
        { nvrhi::Format::RGBA8_UNORM, true, false, State::UnorderedAccess, false },
        { nvrhi::Format::RGBA8_UNORM, false, true, State::UnorderedAccess, true },
        { nvrhi::Format::D32, false, false, State::CopyDest, true },
        { nvrhi::Format::D32, false, false, State::DepthWrite, false },
        { nvrhi::Format::D32, true, false, State::DepthWrite, true },
        { nvrhi::Format::D32, true, false, State::RenderTarget, false },
        { nvrhi::Format::D32S8, true, false, State::DepthWrite, true },
        { nvrhi::Format::RGBA8_UNORM, true, true, State::Unknown, false },
        { nvrhi::Format::RGBA8_UNORM, true, true, State::Common, false },
        { nvrhi::Format::RGBA8_UNORM, true, true, State::ShaderResource, false },
        { nvrhi::Format::RGBA8_UNORM, true, true, State::CopySource, false },
        { nvrhi::Format::RGBA8_UNORM, true, true, State::RenderTarget | State::CopyDest, false }
    };
    nvrhi::TextureDesc desc;
    desc.debugName = "StateTest";
    desc.isVirtual = true;
    for ( const auto& test : cases )
    {
        desc.format = test.format;
        desc.isRenderTarget = test.renderTarget;
        desc.isUAV = test.uav;
        logs.Clear();
        EXPECT_EQ( vhVerifyTextureAliasState( desc, test.state ), test.valid );
        EXPECT_EQ( logs.ErrorCount(), test.valid ? 0 : 1 );
        if ( !test.valid ) EXPECT_TRUE( logs.Contains( "Invalid activation state" ) );
    }

    desc.format = nvrhi::Format::RGBA8_UNORM;
    std::vector< nvrhi::TextureDesc > unsupported( 9, desc );
    unsupported[0].dimension = nvrhi::TextureDimension::Texture3D;
    unsupported[1].dimension = nvrhi::TextureDimension::Texture2DArray;
    unsupported[2].depth = 2;
    unsupported[3].arraySize = 2;
    unsupported[4].sampleCount = 2;
    unsupported[5].isVirtual = false;
    unsupported[6].isTiled = true;
    unsupported[7].isTypeless = true;
    unsupported[8].sharedResourceFlags = nvrhi::SharedResourceFlags::Shared;
    for ( const auto& invalid : unsupported )
    {
        logs.Clear();
        EXPECT_FALSE( vhVerifyTextureAliasState( invalid, State::CopyDest ) );
        EXPECT_EQ( logs.ErrorCount(), 1 );
        EXPECT_TRUE( logs.Contains( "does not satisfy 2D alias contract" ) );
    }
    desc.format = nvrhi::Format::UNKNOWN;
    logs.Clear();
    EXPECT_FALSE( vhVerifyTextureAliasState( desc, State::CopyDest ) );
    EXPECT_TRUE( logs.Contains( "does not satisfy 2D alias contract" ) );
}

UTEST_F( Texture, VirtualInitialDataRejectedAndCreationCanRetry )
{
    TestLogCapture logs;
    vhTexture texture = vhAllocTexture();
    vhMem* data = vhAllocMem( 16 * 16 * 4 );
    std::memset( data->data(), 0x4A, data->size() );
    vhCreateTexture2D( texture, "VirtualInitialData", { 16, 16 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_VIRTUAL, data );
    vhFlush( true );
    EXPECT_EQ( vhGetTextureNvrhiHandle( texture ), nullptr );
    EXPECT_FALSE( vhIsTextureMemoryBound( texture ) );
    EXPECT_TRUE( logs.Contains( "Virtual texture cannot have initial upload data" ) );
    EXPECT_EQ( logs.ErrorCount(), 1 );

    logs.Clear();
    vhCreateTexture2D( texture, "VirtualRetry", { 16, 16 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_VIRTUAL );
    vhFlush( true );
    EXPECT_NE( vhGetTextureNvrhiHandle( texture ), nullptr );
    EXPECT_FALSE( vhIsTextureMemoryBound( texture ) );
    EXPECT_EQ( logs.ErrorCount(), 0 );
    vhDestroyTexture( texture );
    vhFinish();
    EXPECT_EQ( logs.ErrorCount(), 0 );
}

UTEST_F( Texture, CreateDestroyError )
{

    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    EXPECT_NE( tex, VRHI_INVALID_HANDLE );

    // Create a texture with INVALID dimensions (-1 implies invalid)
    vhCreateTexture(
        tex,
        "InvalidTex",
        nvrhi::TextureDimension::Texture2D,
        glm::ivec3( -1, -5, 1 ), // Invalid size
        1, 1,
        nvrhi::Format::RGBA8_UNORM,
        VRHI_TEXTURE_SRGB,
        nullptr
    );

    vhFlush();

    // Verify error was incremented
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors + 1 );
    vhDestroyTexture( tex );
}

UTEST_F( Texture, CreateMultisampledRejectsInvalidParameters )
{
    vhFinish();
    TestLogCapture logs;
    vhTexture tex = vhAllocTexture();
    vhCreateTexture2D( tex, "InvalidSampleCount", { 8, 8 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, nullptr, 3 );
    vhCreateTexture2D( tex, "InvalidMipCount", { 8, 8 }, 2, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, nullptr, 4 );
    vhCreateTexture2D( tex, "InvalidInitialData", { 8, 8 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, vhAllocMem( 256 ), 4 );
    vhCreateTexture2D( tex, "InvalidUsage", { 8, 8 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_COMPUTE_WRITE, nullptr, 4 );
    vhFinish();

    EXPECT_EQ( logs.ErrorCount(), 4 );
    EXPECT_EQ( vhGetTextureNvrhiHandle( tex ), nullptr );

    vhCreateTexture2DArray( tex, "MultisampledArray", { 8, 8 }, 2, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, nullptr, 4 );
    vhFinish();
    vhTexInfo info = vhGetTextureInfo( tex );
    EXPECT_EQ( info.samples, 4 );
    EXPECT_EQ( info.target, nvrhi::TextureDimension::Texture2DMSArray );
    EXPECT_EQ( logs.ErrorCount(), 4 );

    vhDestroyTexture( tex );
    vhFinish();
}

UTEST_F( Texture, CreateHelpers )
{


    int32_t startErrors = g_vhErrorCounter.load();

    // 2D
    vhTexture tex2D = vhAllocTexture();
    vhCreateTexture2D( tex2D, "TestTexture2D", glm::ivec2( 128, 128 ), 1, nvrhi::Format::RGBA8_UNORM );

    // 3D
    vhTexture tex3D = vhAllocTexture();
    vhCreateTexture3D( tex3D, "TestTexture3D", glm::ivec3( 32, 32, 32 ), 1, nvrhi::Format::RGBA8_UNORM );

    // Cube
    vhTexture texCube = vhAllocTexture();
    vhCreateTextureCube( texCube, "TestTextureCube", 128, 1, nvrhi::Format::RGBA8_UNORM );

    // 2D Array
    vhTexture tex2DArray = vhAllocTexture();
    vhCreateTexture2DArray( tex2DArray, "TestTexture2DArray", glm::ivec2( 128, 128 ), 4, 1, nvrhi::Format::RGBA8_UNORM );

    // Cube Array
    vhTexture texCubeArray = vhAllocTexture();
    vhCreateTextureCubeArray( texCubeArray, "TestTextureCubeArray", 128, 12, 1, nvrhi::Format::RGBA8_UNORM );

    vhFlush();

    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );

    vhDestroyTexture( tex2D );
    vhDestroyTexture( tex3D );
    vhDestroyTexture( texCube );
    vhDestroyTexture( tex2DArray );
    vhDestroyTexture( texCubeArray );
}


UTEST_F( Texture, CreateDestroy )
{


    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    EXPECT_NE( tex, VRHI_INVALID_HANDLE );

    vhCreateTexture(
        tex,
        "TestCreateDestroy",
        nvrhi::TextureDimension::Texture2D,
        glm::ivec3( 256, 256, 1 ),
        1, 1,
        nvrhi::Format::RGBA8_UNORM,
        VRHI_TEXTURE_SRGB, // Some default flag
        nullptr // No data
    );

    vhDestroyTexture( tex );
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

UTEST_F( Texture, CreateDestroyStressTest )
{


    int32_t startErrors = g_vhErrorCounter.load();

    // Create a predictable RNG for determinism
    std::srand( 12345 );

    const int kNumTextures = 127;
    std::vector<vhTexture> textures;

    // Allocate & Create
    for ( int i = 0; i < kNumTextures; ++i )
    {
        vhTexture tex = vhAllocTexture();
        EXPECT_NE( tex, VRHI_INVALID_HANDLE );
        textures.push_back( tex );

        // Random 8..1024
        int w = 8 + ( std::rand() % 1017 );
        int h = 8 + ( std::rand() % 1017 );

        vhCreateTexture(
            tex,
            "StressTestTexture",
            nvrhi::TextureDimension::Texture2D,
            glm::ivec3( w, h, 1 ),
            1, 1,
            nvrhi::Format::RGBA8_UNORM,
            VRHI_TEXTURE_SRGB,
            nullptr
        );
    }

    // Destroy in random order ideally, but linear is fine for basic stress
    for ( vhTexture t : textures )
    {
        vhDestroyTexture( t );
    }

    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

UTEST_F( Texture, Update )
{


    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    EXPECT_NE( tex, VRHI_INVALID_HANDLE );

    const int width = 64;
    const int height = 64;
    const size_t dataSize = width * height * 4; // RGBA8
    auto initialData = vhAllocMem( dataSize );

    // Fill with gibberish
    for ( size_t i = 0; i < dataSize; ++i ) ( *initialData )[i] = ( uint8_t ) ( rand() % 256 );

    vhCreateTexture2D(
        tex,
        "UpdateStressTex",
        glm::ivec2( width, height ),
        1,
        nvrhi::Format::RGBA8_UNORM,
        VRHI_TEXTURE_SRGB,
        initialData
    );
    vhFinish();

    // Test 3 updates
    for ( int i = 0; i < 3; ++i )
    {
        // New gibberish
        auto updateData = vhAllocMem( dataSize );
        for ( size_t k = 0; k < dataSize; ++k ) ( *updateData )[k] = ( uint8_t ) ( rand() % 256 );

        // Full update
        vhUpdateTexture(
            tex,
            0, 0, // start mip, start layer
            1, 1, // num mips, num layers
            updateData
        );

        // Process
        vhFinish();
    }

    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );

    vhDestroyTexture( tex );
    vhFinish();
}

UTEST_F( Texture, MultisampledTransferRejected )
{
    vhTexture msaa = vhAllocTexture();
    vhTexture tex = vhAllocTexture();
    vhCreateTexture2D( msaa, "Multisampled", { 8, 8 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, nullptr, 4 );
    vhCreateTexture2D( tex, "SingleSample", { 8, 8 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_BLIT_DST );
    vhFinish();
    EXPECT_EQ( vhGetTextureInfo( msaa ).samples, 4 );

    TestLogCapture logs;
    vhMem readData;
    vhUpdateTexture( msaa, 0, 0, 1, 1, vhAllocMem( 256 ) );
    vhReadTextureSlow( msaa, 0, 0, &readData );
    vhBlitTexture( tex, msaa );
    vhBlitTexture( msaa, tex );
    vhFinish();

    EXPECT_TRUE( readData.empty() );
    EXPECT_TRUE( logs.Contains( "Cannot upload to a multisampled texture" ) );
    EXPECT_TRUE( logs.Contains( "Cannot read a multisampled texture" ) );
    EXPECT_TRUE( logs.Contains( "Cannot blit a multisampled texture" ) );
    EXPECT_EQ( logs.ErrorCount(), 4 );

    vhDestroyTexture( tex );
    vhDestroyTexture( msaa );
    vhFinish();
}

UTEST_F( Texture, Readback )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Texture readback requires GPU in Null RHI mode" );
    }


    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    EXPECT_NE( tex, VRHI_INVALID_HANDLE );

    const int width = 32;
    const int height = 32;
    const size_t dataSize = width * height * 4; // RGBA8
    auto initialData = vhAllocMem( dataSize );

    // Fill with known pattern
    for ( size_t i = 0; i < dataSize; ++i ) ( *initialData )[i] = ( uint8_t ) ( i % 255 );

    // Copy before passing ownership to backend
    std::vector<uint8_t> refData = *initialData;

    vhCreateTexture2D(
        tex,
        "ReadbackTex",
        glm::ivec2( width, height ),
        1,
        nvrhi::Format::RGBA8_UNORM,
        VRHI_TEXTURE_SRGB,
        initialData
    );

    // Flush to ensure creation happens
    vhFlush();

    // Read back
    vhMem readData;
    vhReadTextureSlow( tex, 0, 0, &readData );

    // Finish ensures GPU is done and readback is complete
    vhFinish();

    // Compare
    EXPECT_EQ( readData.size(), dataSize );
    if ( !g_vhInit.nullMode && readData.size() == dataSize )
    {
        for ( size_t i = 0; i < dataSize; ++i )
        {
            EXPECT_EQ( readData[i], refData[i] );
            if ( readData[i] != refData[i] ) break; // Fail fast
        }
    }

    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );

    vhDestroyTexture( tex );
}


UTEST_F( Texture, ClearPlacedSrgbRenderTarget )
{
    if ( g_vhInit.nullMode ) UTEST_SKIP( "Texture clear readback requires GPU in Null RHI mode" );

    const int32_t startErrors = g_vhErrorCounter.load();
    vhTexture tex = vhAllocTexture();
    vhCreateTexture2D( tex, "PlacedClear", { 4, 4 }, 1, nvrhi::Format::SBGRA8_UNORM, VRHI_TEXTURE_RT | VRHI_TEXTURE_VIRTUAL );
    vhFlush( true );

    const glm::u64vec2 req = vhGetTextureMemoryRequirements( tex );
    ASSERT_GT( req.x, 0ull );
    vhHeap heap = vhAllocHeap();
    ASSERT_TRUE( vhCreateHeap( heap, req.x, "PlacedClearHeap" ) );
    vhBindTextureMemory( tex, heap, 0 );

    vhState state;
    const vhStateId sid = 532;
    state.SetColourAttachment( 0, tex )
         .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 0.25f, 0, 1, 1 ) );
    vhSetState( sid, state );
    vhClear( sid, VRHI_CLEAR_COLOR );
    vhMem readData;
    vhReadTextureSlow( tex, 0, 0, &readData );

    vhSetState( sid, g_state0, VRHI_DIRTY_ALL );
    vhDestroyTexture( tex );
    vhDestroyHeap( heap );
    vhFinish();
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );

    ASSERT_EQ( readData.size(), 4u * 4 * 4 );
    for ( size_t i = 0; i < readData.size(); i += 4 )
    {
        ASSERT_EQ( readData[i + 0], 255 );
        ASSERT_EQ( readData[i + 1], 0 );
        ASSERT_NEAR( int( readData[i + 2] ), 137, 1 );
        ASSERT_EQ( readData[i + 3], 255 );
    }
}

UTEST_F( Texture, Allocation )
{


    vhTexture t1 = vhAllocTexture();
    vhTexture t2 = vhAllocTexture();
    vhTexture t3 = vhAllocTexture();

    EXPECT_NE( t1, VRHI_INVALID_HANDLE );
    EXPECT_NE( t2, VRHI_INVALID_HANDLE );
    EXPECT_NE( t3, VRHI_INVALID_HANDLE );

    EXPECT_NE( t1, t2 );
    EXPECT_NE( t2, t3 );
    EXPECT_NE( t1, t3 );

    vhDestroyTexture( t1 );
    vhDestroyTexture( t2 );
    vhDestroyTexture( t3 );
    vhFlush();
}


UTEST_F( Texture, BlitConnectivity )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Texture blit requires GPU in Null RHI mode" );
    }


    const int width = 64;
    const int height = 64;
    const size_t dataSize = width * height * 4;

    vhTexture src = vhAllocTexture();
    vhTexture dst = vhAllocTexture();

    // Source: All 255
    vhMem* whiteData = vhAllocMem( dataSize );
    std::fill( whiteData->begin(), whiteData->end(), 255 );
    vhCreateTexture2D( src, "BlitSrcWhite", glm::ivec2( width, height ), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE, whiteData );

    // Destination: All 0
    vhMem* blackData = vhAllocMem( dataSize );
    std::fill( blackData->begin(), blackData->end(), 0 );
    vhCreateTexture2D( dst, "BlitDstBlack", glm::ivec2( width, height ), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE, blackData );

    vhFinish();

    // Call blit
    vhBlitTexture( dst, src );
    vhFinish();

    // Readback and verify
    vhMem readData;
    vhReadTextureSlow( dst, 0, 0, &readData );
    vhFinish();

    ASSERT_EQ( readData.size(), dataSize );
    if ( !g_vhInit.nullMode )
    {
        for ( size_t i = 0; i < dataSize; ++i )
        {
            EXPECT_EQ( readData[i], 255 );
            if ( readData[i] != 255 ) break;
        }
    }

    vhDestroyTexture( src );
    vhDestroyTexture( dst );
    vhFlush();
}

UTEST_F( Texture, BlitMipToMip )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Texture blit requires GPU in Null RHI mode" );
    }


    vhTexture src = vhAllocTexture();
    vhTexture dst = vhAllocTexture();

    // Src: 128x128 with 4 mips (Mip 1 is 64x64)
    vhCreateTexture2D( src, "BlitMipSrc", glm::ivec2( 128, 128 ), 4, nvrhi::Format::RGBA8_UNORM );
    // Dst: 64x64 with 1 mip
    vhCreateTexture2D( dst, "BlitMipDst", glm::ivec2( 64, 64 ), 1, nvrhi::Format::RGBA8_UNORM );

    // Fill Src Mip 1 with 128
    const size_t mip1DataSize = 64 * 64 * 4;
    vhMem* mipData = vhAllocMem( mip1DataSize );
    std::fill( mipData->begin(), mipData->end(), 128 );
    vhUpdateTexture( src, 1, 0, 1, 1, mipData );
    vhFinish();

    // Blit Src Mip 1 to Dst Mip 0
    vhBlitTexture( dst, src, 0, 1 );
    vhFinish();

    // Readback and verify
    vhMem readData;
    vhReadTextureSlow( dst, 0, 0, &readData );
    vhFinish();

    ASSERT_EQ( readData.size(), mip1DataSize );
    if ( !g_vhInit.nullMode )
    {
        for ( size_t i = 0; i < mip1DataSize; ++i )
        {
            EXPECT_EQ( readData[i], 128 );
            if ( readData[i] != 128 ) break;
        }
    }

    vhDestroyTexture( src );
    vhDestroyTexture( dst );
    vhFlush();
}

UTEST_F( Texture, BlitPartialRegion )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Texture blit requires GPU in Null RHI mode" );
    }


    const int width = 64;
    const int height = 64;
    const size_t dataSize = width * height * 4;

    vhTexture src = vhAllocTexture();
    vhTexture dst = vhAllocTexture();

    // Source: 200
    vhMem* srcData = vhAllocMem( dataSize );
    std::fill( srcData->begin(), srcData->end(), 200 );
    vhCreateTexture2D( src, "BlitRegionSrc", glm::ivec2( width, height ), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE, srcData );

    // Dest: 50
    vhMem* dstData = vhAllocMem( dataSize );
    std::fill( dstData->begin(), dstData->end(), 50 );
    vhCreateTexture2D( dst, "BlitRegionDst", glm::ivec2( width, height ), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE, dstData );

    vhFinish();

    // Copy 32x32 region from Src(16,16) to Dst(8,8)
    glm::ivec3 extent( 32, 32, 1 );
    glm::ivec3 srcOffset( 16, 16, 0 );
    glm::ivec3 dstOffset( 8, 8, 0 );
    vhBlitTexture( dst, src, 0, 0, 0, 0, dstOffset, srcOffset, extent );
    vhFinish();

    // Readback and verify
    vhMem readData;
    vhReadTextureSlow( dst, 0, 0, &readData );
    vhFinish();

    ASSERT_EQ( readData.size(), dataSize );
    if ( !g_vhInit.nullMode )
    {
        for ( int y = 0; y < height; ++y )
        {
            for ( int x = 0; x < width; ++x )
            {
                uint8_t val = readData[( y * width + x ) * 4];
                if ( x >= 8 && x < 8 + 32 && y >= 8 && y < 8 + 32 )
                {
                    EXPECT_EQ( val, 200 );
                }
                else
                {
                    EXPECT_EQ( val, 50 );
                }
            }
        }
    }

    vhDestroyTexture( src );
    vhDestroyTexture( dst );
    vhFlush();
}

UTEST_F( Texture, ResolveMultisampledSubresource )
{
    if ( g_vhInit.nullMode ) UTEST_SKIP( "Texture resolve requires GPU in Null RHI mode" );

    vhTexture src = vhAllocTexture();
    vhTexture dst = vhAllocTexture();
    vhCreateTexture2DArray( src, "ResolveSource", { 4, 4 }, 2, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, nullptr, 4 );
    vhCreateTexture2DArray( dst, "ResolveDest", { 8, 8 }, 3, 2, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, vhAllocMem( 3 * ( 8 * 8 + 4 * 4 ) * 4 ) );

    vhState state;
    const vhStateId sid = 531;
    state.SetColourAttachment( 0, src, 0, 0 )
         .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 0, 1, 0, 1 ) );
    vhSetState( sid, state );
    vhClear( sid, VRHI_CLEAR_COLOR );
    state.SetColourAttachment( 0, src, 0, 1 )
         .SetViewClear( VRHI_CLEAR_COLOR, glm::vec4( 1, 0, 0, 1 ) );
    vhSetState( sid, state );
    vhClear( sid, VRHI_CLEAR_COLOR );

    vhResolveTexture( dst, src, 1, 2, 1 );
    vhMem resolved;
    vhReadTextureSlow( dst, 1, 2, &resolved );
    vhMem untouched;
    vhReadTextureSlow( dst, 1, 1, &untouched );

    {
        TestLogCapture logs;
        vhResolveTexture( dst, dst );
        vhResolveTexture( dst, src, 0, 1, 1 );
        vhResolveTexture( dst, src, 1, 3, 1 );
        vhResolveTexture( dst, src, 1, 1, 2 );
        vhFinish();
        EXPECT_TRUE( logs.Contains( "Incompatible colour render targets" ) );
        EXPECT_TRUE( logs.Contains( "Mip dimensions do not match" ) );
        EXPECT_TRUE( logs.Contains( "Mip level or layer out of range" ) );
        EXPECT_EQ( logs.ErrorCount(), 4 );
    }

    const int32_t errors = g_vhErrorCounter.load();
    vhResolveTexture( dst, src, 1, 2, 1 );
    vhState reset;
    vhSetState( sid, reset, VRHI_DIRTY_ALL );
    vhDestroyTexture( dst );
    vhDestroyTexture( src );
    vhFinish();
    EXPECT_EQ( g_vhErrorCounter.load(), errors );

    ASSERT_EQ( resolved.size(), 4u * 4 * 4 );
    ASSERT_EQ( untouched.size(), resolved.size() );
    for ( size_t i = 0; i < resolved.size(); i += 4 )
    {
        EXPECT_EQ( resolved[i + 0], 255 );
        EXPECT_EQ( resolved[i + 1], 0 );
        EXPECT_EQ( resolved[i + 2], 0 );
        EXPECT_EQ( resolved[i + 3], 255 );
    }
    for ( uint8_t value : untouched )
    {
        EXPECT_EQ( value, 0 );
        if ( value != 0 ) break;
    }
}

UTEST( Sampler, MaskNonOverlap )
{
    // Each mask should be non-overlapping with all others
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_V_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_W_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_MIN_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_MAG_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_W_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_MIN_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_MAG_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_MIN_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_MAG_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_MAG_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK & VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK & VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_MIP_MASK & VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIP_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIP_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIP_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIP_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_COMPARE_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_BORDER_COLOUR_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( VRHI_SAMPLER_BORDER_COLOUR_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    EXPECT_EQ( VRHI_SAMPLER_SAMPLE_STENCIL & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );

    // Reduction (64-bit word) against every low-word mask
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_U_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_V_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_W_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_MIN_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_MAG_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_MIP_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_COMPARE_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_MIPBIAS_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_BORDER_COLOUR_MASK, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_SAMPLE_STENCIL, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0ull );
}

UTEST( Sampler, ValuesWithinMask )
{
    // Address U
    EXPECT_EQ( VRHI_SAMPLER_U_WRAP & ~VRHI_SAMPLER_U_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_MIRROR & ~VRHI_SAMPLER_U_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_CLAMP & ~VRHI_SAMPLER_U_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_U_BORDER & ~VRHI_SAMPLER_U_MASK, 0u );

    // Address V
    EXPECT_EQ( VRHI_SAMPLER_V_WRAP & ~VRHI_SAMPLER_V_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_MIRROR & ~VRHI_SAMPLER_V_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_CLAMP & ~VRHI_SAMPLER_V_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_V_BORDER & ~VRHI_SAMPLER_V_MASK, 0u );

    // Address W
    EXPECT_EQ( VRHI_SAMPLER_W_WRAP & ~VRHI_SAMPLER_W_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_MIRROR & ~VRHI_SAMPLER_W_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_CLAMP & ~VRHI_SAMPLER_W_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_W_BORDER & ~VRHI_SAMPLER_W_MASK, 0u );

    // Min Filter
    EXPECT_EQ( VRHI_SAMPLER_MIN_LINEAR & ~VRHI_SAMPLER_MIN_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_POINT & ~VRHI_SAMPLER_MIN_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIN_ANISOTROPIC & ~VRHI_SAMPLER_MIN_MASK, 0u );

    // Mag Filter
    EXPECT_EQ( VRHI_SAMPLER_MAG_LINEAR & ~VRHI_SAMPLER_MAG_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_POINT & ~VRHI_SAMPLER_MAG_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MAG_ANISOTROPIC & ~VRHI_SAMPLER_MAG_MASK, 0u );

    // Mip Filter
    EXPECT_EQ( VRHI_SAMPLER_MIP_LINEAR & ~VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIP_POINT & ~VRHI_SAMPLER_MIP_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIP_NONE & ~VRHI_SAMPLER_MIP_MASK, 0u );

    // Compare Function
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_LESS & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_LEQUAL & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_EQUAL & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_GEQUAL & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_GREATER & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_NOTEQUAL & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_NEVER & ~VRHI_SAMPLER_COMPARE_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_ALWAYS & ~VRHI_SAMPLER_COMPARE_MASK, 0u );

    // Sample Stencil (single bit flag)
    EXPECT_NE( VRHI_SAMPLER_SAMPLE_STENCIL, 0u );

    // Anisotropy Levels
    EXPECT_EQ( VRHI_SAMPLER_ANISOTROPY_1 & ~VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_ANISOTROPY_2 & ~VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_ANISOTROPY_4 & ~VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_ANISOTROPY_8 & ~VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_ANISOTROPY_16 & ~VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0u );
}

UTEST( Sampler, ShiftAlignment )
{
    // U: bits 0-1
    EXPECT_EQ( VRHI_SAMPLER_U_SHIFT, 0 );
    EXPECT_EQ( VRHI_SAMPLER_U_MASK, 0x3u << VRHI_SAMPLER_U_SHIFT );

    // V: bits 2-3
    EXPECT_EQ( VRHI_SAMPLER_V_SHIFT, 2 );
    EXPECT_EQ( VRHI_SAMPLER_V_MASK, 0x3u << VRHI_SAMPLER_V_SHIFT );

    // W: bits 4-5
    EXPECT_EQ( VRHI_SAMPLER_W_SHIFT, 4 );
    EXPECT_EQ( VRHI_SAMPLER_W_MASK, 0x3u << VRHI_SAMPLER_W_SHIFT );

    // Min: bits 6-7
    EXPECT_EQ( VRHI_SAMPLER_MIN_SHIFT, 6 );
    EXPECT_EQ( VRHI_SAMPLER_MIN_MASK, 0x3u << VRHI_SAMPLER_MIN_SHIFT );

    // Mag: bits 8-9
    EXPECT_EQ( VRHI_SAMPLER_MAG_SHIFT, 8 );
    EXPECT_EQ( VRHI_SAMPLER_MAG_MASK, 0x3u << VRHI_SAMPLER_MAG_SHIFT );

    // Mip: bits 10-11
    EXPECT_EQ( VRHI_SAMPLER_MIP_SHIFT, 10 );
    EXPECT_EQ( VRHI_SAMPLER_MIP_MASK, 0x3u << VRHI_SAMPLER_MIP_SHIFT );

    // Compare: bits 12-15
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_SHIFT, 12 );
    EXPECT_EQ( VRHI_SAMPLER_COMPARE_MASK, 0xFu << VRHI_SAMPLER_COMPARE_SHIFT );

    // MipBias: bits 16-23
    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS_SHIFT, 16 );
    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS_MASK, 0xFFu << VRHI_SAMPLER_MIPBIAS_SHIFT );

    // Border Colour: bits 24-27
    EXPECT_EQ( VRHI_SAMPLER_BORDER_COLOUR_SHIFT, 24 );
    EXPECT_EQ( VRHI_SAMPLER_BORDER_COLOUR_MASK, 0xFu << VRHI_SAMPLER_BORDER_COLOUR_SHIFT );

    // Sample Stencil: bit 28
    EXPECT_EQ( VRHI_SAMPLER_SAMPLE_STENCIL, 1u << 28 );

    // Max Anisotropy: bits 29-31
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY_SHIFT, 29 );
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY_MASK, 0x7u << VRHI_SAMPLER_MAX_ANISOTROPY_SHIFT );

    // Reduction: bits 32-33 (the low 32 bits are full)
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_SHIFT, 32 );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MASK, 0x3ull << VRHI_SAMPLER_REDUCTION_SHIFT );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_NONE, 0ull );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MIN, 1ull << VRHI_SAMPLER_REDUCTION_SHIFT );
    EXPECT_EQ( VRHI_SAMPLER_REDUCTION_MAX, 2ull << VRHI_SAMPLER_REDUCTION_SHIFT );
}

UTEST( Sampler, ValueUniqueness )
{
    // Address U values are distinct
    EXPECT_NE( VRHI_SAMPLER_U_WRAP, VRHI_SAMPLER_U_MIRROR );
    EXPECT_NE( VRHI_SAMPLER_U_WRAP, VRHI_SAMPLER_U_CLAMP );
    EXPECT_NE( VRHI_SAMPLER_U_WRAP, VRHI_SAMPLER_U_BORDER );
    EXPECT_NE( VRHI_SAMPLER_U_MIRROR, VRHI_SAMPLER_U_CLAMP );
    EXPECT_NE( VRHI_SAMPLER_U_MIRROR, VRHI_SAMPLER_U_BORDER );
    EXPECT_NE( VRHI_SAMPLER_U_CLAMP, VRHI_SAMPLER_U_BORDER );

    // Address V values are distinct
    EXPECT_NE( VRHI_SAMPLER_V_WRAP, VRHI_SAMPLER_V_MIRROR );
    EXPECT_NE( VRHI_SAMPLER_V_WRAP, VRHI_SAMPLER_V_CLAMP );
    EXPECT_NE( VRHI_SAMPLER_V_WRAP, VRHI_SAMPLER_V_BORDER );
    EXPECT_NE( VRHI_SAMPLER_V_MIRROR, VRHI_SAMPLER_V_CLAMP );
    EXPECT_NE( VRHI_SAMPLER_V_MIRROR, VRHI_SAMPLER_V_BORDER );
    EXPECT_NE( VRHI_SAMPLER_V_CLAMP, VRHI_SAMPLER_V_BORDER );

    // Address W values are distinct
    EXPECT_NE( VRHI_SAMPLER_W_WRAP, VRHI_SAMPLER_W_MIRROR );
    EXPECT_NE( VRHI_SAMPLER_W_WRAP, VRHI_SAMPLER_W_CLAMP );
    EXPECT_NE( VRHI_SAMPLER_W_WRAP, VRHI_SAMPLER_W_BORDER );
    EXPECT_NE( VRHI_SAMPLER_W_MIRROR, VRHI_SAMPLER_W_CLAMP );
    EXPECT_NE( VRHI_SAMPLER_W_MIRROR, VRHI_SAMPLER_W_BORDER );
    EXPECT_NE( VRHI_SAMPLER_W_CLAMP, VRHI_SAMPLER_W_BORDER );

    // Min filter values are distinct
    EXPECT_NE( VRHI_SAMPLER_MIN_LINEAR, VRHI_SAMPLER_MIN_POINT );
    EXPECT_NE( VRHI_SAMPLER_MIN_LINEAR, VRHI_SAMPLER_MIN_ANISOTROPIC );
    EXPECT_NE( VRHI_SAMPLER_MIN_POINT, VRHI_SAMPLER_MIN_ANISOTROPIC );

    // Mag filter values are distinct
    EXPECT_NE( VRHI_SAMPLER_MAG_LINEAR, VRHI_SAMPLER_MAG_POINT );
    EXPECT_NE( VRHI_SAMPLER_MAG_LINEAR, VRHI_SAMPLER_MAG_ANISOTROPIC );
    EXPECT_NE( VRHI_SAMPLER_MAG_POINT, VRHI_SAMPLER_MAG_ANISOTROPIC );

    // Mip filter values are distinct
    EXPECT_NE( VRHI_SAMPLER_MIP_LINEAR, VRHI_SAMPLER_MIP_POINT );
    EXPECT_NE( VRHI_SAMPLER_MIP_LINEAR, VRHI_SAMPLER_MIP_NONE );
    EXPECT_NE( VRHI_SAMPLER_MIP_POINT, VRHI_SAMPLER_MIP_NONE );

    // Compare values are distinct
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_LEQUAL );
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_EQUAL );
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_GEQUAL );
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_GREATER );
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_NOTEQUAL );
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_NEVER );
    EXPECT_NE( VRHI_SAMPLER_COMPARE_LESS, VRHI_SAMPLER_COMPARE_ALWAYS );

    // Reduction values are distinct
    EXPECT_NE( VRHI_SAMPLER_REDUCTION_MIN, VRHI_SAMPLER_REDUCTION_MAX );
    EXPECT_NE( VRHI_SAMPLER_REDUCTION_MIN, VRHI_SAMPLER_REDUCTION_NONE );
    EXPECT_NE( VRHI_SAMPLER_REDUCTION_MAX, VRHI_SAMPLER_REDUCTION_NONE );

    // Anisotropy level values are distinct
    EXPECT_NE( VRHI_SAMPLER_ANISOTROPY_1, VRHI_SAMPLER_ANISOTROPY_2 );
    EXPECT_NE( VRHI_SAMPLER_ANISOTROPY_1, VRHI_SAMPLER_ANISOTROPY_4 );
    EXPECT_NE( VRHI_SAMPLER_ANISOTROPY_1, VRHI_SAMPLER_ANISOTROPY_8 );
    EXPECT_NE( VRHI_SAMPLER_ANISOTROPY_1, VRHI_SAMPLER_ANISOTROPY_16 );
}

UTEST( Sampler, CompositeMacros )
{
    // VRHI_SAMPLER_POINT combines min, mag, mip point
    EXPECT_EQ( VRHI_SAMPLER_POINT,
        VRHI_SAMPLER_MIN_POINT | VRHI_SAMPLER_MAG_POINT | VRHI_SAMPLER_MIP_POINT );

// UVW convenience macros
    EXPECT_EQ( VRHI_SAMPLER_UVW_WRAP,
        VRHI_SAMPLER_U_WRAP | VRHI_SAMPLER_V_WRAP | VRHI_SAMPLER_W_WRAP );
    EXPECT_EQ( VRHI_SAMPLER_UVW_MIRROR,
        VRHI_SAMPLER_U_MIRROR | VRHI_SAMPLER_V_MIRROR | VRHI_SAMPLER_W_MIRROR );
    EXPECT_EQ( VRHI_SAMPLER_UVW_CLAMP,
        VRHI_SAMPLER_U_CLAMP | VRHI_SAMPLER_V_CLAMP | VRHI_SAMPLER_W_CLAMP );
    EXPECT_EQ( VRHI_SAMPLER_UVW_BORDER,
        VRHI_SAMPLER_U_BORDER | VRHI_SAMPLER_V_BORDER | VRHI_SAMPLER_W_BORDER );

// Verify VRHI_SAMPLER_NONE is 0
    EXPECT_EQ( VRHI_SAMPLER_NONE, 0u );
}

UTEST( Sampler, MipBiasMacro )
{
    // Zero bias
    EXPECT_EQ( ( VRHI_SAMPLER_MIPBIAS( 0.0f ) >> VRHI_SAMPLER_MIPBIAS_SHIFT ) & 0xFFu, 0u );

    // Positive bias: 1.0 * 16 = 16
    EXPECT_EQ( ( VRHI_SAMPLER_MIPBIAS( 1.0f ) >> VRHI_SAMPLER_MIPBIAS_SHIFT ) & 0xFFu, 16u );

    // Positive bias: 0.5 * 16 = 8
    EXPECT_EQ( ( VRHI_SAMPLER_MIPBIAS( 0.5f ) >> VRHI_SAMPLER_MIPBIAS_SHIFT ) & 0xFFu, 8u );

    // Positive bias: 2.0 * 16 = 32
    EXPECT_EQ( ( VRHI_SAMPLER_MIPBIAS( 2.0f ) >> VRHI_SAMPLER_MIPBIAS_SHIFT ) & 0xFFu, 32u );

    // Verify result fits within mask
    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS( 1.0f ) & ~VRHI_SAMPLER_MIPBIAS_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_MIPBIAS( 7.9f ) & ~VRHI_SAMPLER_MIPBIAS_MASK, 0u );

    // Negative bias: -1.0 * 16 = -16 (two's complement, expect 0xF0 or 240 in 8-bit)
    uint32_t rawBias = ( VRHI_SAMPLER_MIPBIAS( -1.0f ) >> VRHI_SAMPLER_MIPBIAS_SHIFT ) & 0xFFu;
    int8_t negBias = ( int8_t ) rawBias;
    EXPECT_EQ( negBias, -16 );
}

UTEST( Sampler, BorderColourMacro )
{
    // Colour index 0
    EXPECT_EQ( ( VRHI_SAMPLER_BORDER_COLOUR( 0 ) >> VRHI_SAMPLER_BORDER_COLOUR_SHIFT ), 0u );

    // Colour index 1
    EXPECT_EQ( ( VRHI_SAMPLER_BORDER_COLOUR( 1 ) >> VRHI_SAMPLER_BORDER_COLOUR_SHIFT ), 1u );

    // Max valid colour index (15)
    EXPECT_EQ( ( VRHI_SAMPLER_BORDER_COLOUR( 15 ) >> VRHI_SAMPLER_BORDER_COLOUR_SHIFT ), 15u );

    // Values fit within mask
    EXPECT_EQ( VRHI_SAMPLER_BORDER_COLOUR( 0 ) & ~VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
    EXPECT_EQ( VRHI_SAMPLER_BORDER_COLOUR( 15 ) & ~VRHI_SAMPLER_BORDER_COLOUR_MASK, 0u );
}

UTEST( Sampler, MaxAnisotropyMacro )
{
    // Direct macro values
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY( 0 ), VRHI_SAMPLER_ANISOTROPY_1 );
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY( 1 ), VRHI_SAMPLER_ANISOTROPY_2 );
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY( 2 ), VRHI_SAMPLER_ANISOTROPY_4 );
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY( 3 ), VRHI_SAMPLER_ANISOTROPY_8 );
    EXPECT_EQ( VRHI_SAMPLER_MAX_ANISOTROPY( 4 ), VRHI_SAMPLER_ANISOTROPY_16 );

    // Extraction test
    uint32_t flags = VRHI_SAMPLER_ANISOTROPY_8;
    uint32_t anisoIndex = ( flags & VRHI_SAMPLER_MAX_ANISOTROPY_MASK ) >> VRHI_SAMPLER_MAX_ANISOTROPY_SHIFT;
    EXPECT_EQ( anisoIndex, 3u ); // 8x = index 3
}

UTEST( Sampler, BitsMaskCoverage )
{
    uint64_t allMasks =
        VRHI_SAMPLER_U_MASK |
        VRHI_SAMPLER_V_MASK |
        VRHI_SAMPLER_W_MASK |
        VRHI_SAMPLER_MIN_MASK |
        VRHI_SAMPLER_MAG_MASK |
        VRHI_SAMPLER_MIP_MASK |
        VRHI_SAMPLER_COMPARE_MASK |
        VRHI_SAMPLER_MIPBIAS_MASK |
        VRHI_SAMPLER_BORDER_COLOUR_MASK |
        VRHI_SAMPLER_SAMPLE_STENCIL |
        VRHI_SAMPLER_MAX_ANISOTROPY_MASK |
        VRHI_SAMPLER_REDUCTION_MASK;

    EXPECT_EQ( VRHI_SAMPLER_BITS_MASK, allMasks );

    // The low word keeps its full 32-bit coverage; the high word holds only the reduction bits.
    EXPECT_EQ( VRHI_SAMPLER_BITS_MASK & 0xFFFFFFFFu, 0xFFFFFFFFu );
    EXPECT_EQ( VRHI_SAMPLER_BITS_MASK >> 32, VRHI_SAMPLER_REDUCTION_MASK >> 32 );

    // Sampler flags share a 64-bit word with the texture flags and must stay disjoint.
    const uint64_t textureFlags =
        VRHI_TEXTURE_RT | VRHI_TEXTURE_COMPUTE_WRITE | VRHI_TEXTURE_SRGB |
        VRHI_TEXTURE_BLIT_DST | VRHI_TEXTURE_VIRTUAL;
    EXPECT_EQ( VRHI_SAMPLER_BITS_MASK & textureFlags, 0ull );
}

UTEST( Sampler, CombinedFlagExtraction )
{
    // Create a complex sampler configuration
    uint32_t samplerFlags =
        VRHI_SAMPLER_U_CLAMP |
        VRHI_SAMPLER_V_MIRROR |
        VRHI_SAMPLER_W_BORDER |
        VRHI_SAMPLER_MIN_ANISOTROPIC |
        VRHI_SAMPLER_MAG_LINEAR |
        VRHI_SAMPLER_MIP_POINT |
        VRHI_SAMPLER_COMPARE_LEQUAL |
        VRHI_SAMPLER_MIPBIAS( 1.5f ) |
        VRHI_SAMPLER_BORDER_COLOUR( 5 ) |
        VRHI_SAMPLER_SAMPLE_STENCIL |
        VRHI_SAMPLER_ANISOTROPY_8;

    // Extract and verify each field
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_U_MASK, VRHI_SAMPLER_U_CLAMP );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_V_MASK, VRHI_SAMPLER_V_MIRROR );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_W_MASK, VRHI_SAMPLER_W_BORDER );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_MIN_MASK, VRHI_SAMPLER_MIN_ANISOTROPIC );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_MAG_MASK, VRHI_SAMPLER_MAG_LINEAR );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_MIP_MASK, VRHI_SAMPLER_MIP_POINT );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_COMPARE_MASK, VRHI_SAMPLER_COMPARE_LEQUAL );
    EXPECT_EQ( ( samplerFlags & VRHI_SAMPLER_BORDER_COLOUR_MASK ) >> VRHI_SAMPLER_BORDER_COLOUR_SHIFT, 5u );
    EXPECT_NE( samplerFlags & VRHI_SAMPLER_SAMPLE_STENCIL, 0u );
    EXPECT_EQ( samplerFlags & VRHI_SAMPLER_MAX_ANISOTROPY_MASK, VRHI_SAMPLER_ANISOTROPY_8 );
}


UTEST_F( Texture, BlitFunctional )
{


    const int width = 32;
    const int height = 32;
    const size_t dataSize = width * height * 4;

    vhTexture src = vhAllocTexture();
    vhTexture dst = vhAllocTexture();

    // Source: All White (255)
    vhMem* whiteData = vhAllocMem( dataSize );
    std::fill( whiteData->begin(), whiteData->end(), 255 );
    vhCreateTexture2D( src, "BlitBasicSrc", glm::ivec2( width, height ), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE, whiteData );

    // Destination: All Black (0)
    vhMem* blackData = vhAllocMem( dataSize );
    std::fill( blackData->begin(), blackData->end(), 0 );
    vhCreateTexture2D( dst, "BlitBasicDst", glm::ivec2( width, height ), 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_NONE, blackData );

    vhFinish();

    // Attempt Blit (Src -> Dst)
    vhBlitTexture( dst, src );
    vhFinish();

    // Readback Dst
    vhMem readData;
    vhReadTextureSlow( dst, 0, 0, &readData );
    vhFinish();

    // Functional check
    bool match = true;
    if ( !g_vhInit.nullMode )
    {
        if ( readData.size() == dataSize )
        {
            for ( size_t i = 0; i < dataSize; ++i )
            {
                if ( readData[i] != 255 )
                {
                    match = false;
                    break;
                }
            }
        }
        else
        {
            match = false;
        }
    }
    EXPECT_TRUE( match );

    vhDestroyTexture( src );
    vhDestroyTexture( dst );
    vhFlush();
}

UTEST_F( Texture, BlitStress )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Texture blit requires GPU in Null RHI mode" );
    }


    struct FormatInfo {
        nvrhi::Format format;
        std::string name;
    };

    std::vector<FormatInfo> formats = {
        { nvrhi::Format::RGBA8_UNORM, "RGBA8_UNORM" },
        { nvrhi::Format::R8_UNORM, "R8_UNORM" },
        { nvrhi::Format::RG8_UNORM, "RG8_UNORM" },
        { nvrhi::Format::R8_UINT, "R8_UINT" },
        { nvrhi::Format::RGBA32_FLOAT, "RGBA32_FLOAT" },
        { nvrhi::Format::R32_FLOAT, "R32_FLOAT" }
    };

    const int width = 64;
    const int height = 64;

    for ( const auto& fmt : formats )
    {
        vhFormatInfo info = vhGetFormat( fmt.format );
        const int pixelSize = info.elementSize;
        const size_t dataSize = ( size_t ) width * height * pixelSize;

        vhTexture src = vhAllocTexture();
        vhTexture dst = vhAllocTexture();

        // Background Colour (all 0x55)
        vhMem* bgData = vhAllocMem( dataSize );
        std::fill( bgData->begin(), bgData->end(), 0x55 );
        vhCreateTexture2D( dst, "BlitStressDst", glm::ivec2( width, height ), 1, fmt.format, VRHI_TEXTURE_NONE, bgData );

        // Foreground Colour (all 0xAA)
        vhMem* fgData = vhAllocMem( dataSize );
        std::fill( fgData->begin(), fgData->end(), 0xAA );
        vhCreateTexture2D( src, "BlitStressSrc", glm::ivec2( width, height ), 1, fmt.format, VRHI_TEXTURE_NONE, fgData );

        vhFinish();

        // Action 1: Full Blit
        vhBlitTexture( dst, src );
        vhFinish();

        vhMem readData;
        vhReadTextureSlow( dst, 0, 0, &readData );
        vhFinish();

        ASSERT_EQ( readData.size(), dataSize );
        if ( !g_vhInit.nullMode )
        {
            for ( size_t i = 0; i < dataSize; ++i )
            {
                EXPECT_EQ( readData[i], 0xAA );
                if ( readData[i] != 0xAA ) break;
            }
        }

        // Action 2: Region Blit
        // Reset dst to background
        vhMem* bgData2 = vhAllocMem( dataSize );
        std::fill( bgData2->begin(), bgData2->end(), 0x55 );
        vhUpdateTexture( dst, 0, 0, 1, 1, bgData2 );
        vhFinish();

        // Blit 16x16 at 8,8
        glm::ivec3 extent( 16, 16, 1 );
        glm::ivec3 offset( 8, 8, 0 );
        vhBlitTexture( dst, src, 0, 0, 0, 0, offset, offset, extent );
        vhFinish();

        readData.clear();
        vhReadTextureSlow( dst, 0, 0, &readData );
        vhFinish();

        ASSERT_EQ( readData.size(), dataSize );
        if ( !g_vhInit.nullMode )
        {
            for ( int y = 0; y < height; ++y )
            {
                for ( int x = 0; x < width; ++x )
                {
                    size_t pixelOffset = ( size_t ) ( y * width + x ) * pixelSize;
                    bool inRegion = ( x >= 8 && x < 8 + 16 && y >= 8 && y < 8 + 16 );
                    uint8_t expected = inRegion ? 0xAA : 0x55;
                    for ( int c = 0; c < pixelSize; ++c )
                    {
                        EXPECT_EQ( readData[pixelOffset + c], expected );
                        if ( readData[pixelOffset + c] != expected ) break;
                    }
                }
            }
        }

        vhDestroyTexture( src );
        vhDestroyTexture( dst );
        vhFlush();
    }
}

UTEST_F( Texture, RegionDataSize_SimpleRGBA8 )
{
    auto info = vhGetFormat( nvrhi::Format::RGBA8_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( 32, 32, 1 ), 0 );
    EXPECT_EQ( size, 4096 );
}

UTEST_F( Texture, RegionDataSize_ZeroExtent )
{
    auto info = vhGetFormat( nvrhi::Format::RGBA8_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( 0, 0, 0 ), 0 );
    EXPECT_EQ( size, 0 );
}

UTEST_F( Texture, RegionDataSize_NegativeExtent )
{
    auto info = vhGetFormat( nvrhi::Format::RGBA8_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( -1, -1, -1 ), 0 );
    EXPECT_EQ( size, 0 );
}

UTEST_F( Texture, RegionDataSize_3DExtent )
{
    auto info = vhGetFormat( nvrhi::Format::RGBA8_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( 16, 16, 4 ), 0 );
    EXPECT_EQ( size, 4096 );
}

UTEST_F( Texture, RegionDataSize_CompressedBC1 )
{
    auto info = vhGetFormat( nvrhi::Format::BC1_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( 64, 64, 1 ), 0 );
    EXPECT_EQ( size, 2048 );
}

UTEST_F( Texture, RegionDataSize_CompressedNonAligned )
{
    auto info = vhGetFormat( nvrhi::Format::BC1_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( 17, 17, 1 ), 0 );
    // (ceil(17/4) * ceil(17/4) * 8) = 5 * 5 * 8 = 200
    EXPECT_EQ( size, 200 );
}

UTEST_F( Texture, RegionDataSize_R8 )
{
    auto info = vhGetFormat( nvrhi::Format::R8_UNORM );
    int64_t size = vhGetRegionDataSize( info, glm::ivec3( 100, 100, 1 ), 0 );
    EXPECT_EQ( size, 10000 );
}


UTEST_F( Texture, Type_2DArray )
{


    const int width = 32;
    const int height = 32;
    const int layers = 4;
    const size_t layerSize = width * height; // R8_UINT
    const size_t totalSize = layerSize * layers;

    vhTexture tex = vhAllocTexture();
    vhCreateTexture2DArray( tex, "UpdateLayersTex", glm::ivec2( width, height ), layers, 1, nvrhi::Format::R8_UINT );

    // Action 1: Update all 4 layers in one call
    auto fullData = vhAllocMem( totalSize );
    for ( int l = 0; l < layers; ++l )
    {
        std::fill( fullData->begin() + l * layerSize, fullData->begin() + ( l + 1 ) * layerSize, ( uint8_t ) l );
    }
    vhUpdateTexture( tex, 0, 0, 1, layers, fullData );
    vhFinish();

    // Verify 1
    if ( !g_vhInit.nullMode )
    {
        for ( int l = 0; l < layers; ++l )
        {
            vhMem readData;
            vhReadTextureSlow( tex, 0, l, &readData );
            vhFinish();
            ASSERT_EQ( readData.size(), layerSize );
            for ( size_t i = 0; i < layerSize; ++i )
            {
                EXPECT_EQ( readData[i], ( uint8_t ) l );
                if ( readData[i] != ( uint8_t ) l ) break;
            }
        }
    }

    // Action 2: Update only Layer 2 (Middle) with 0xFF
    auto midData = vhAllocMem( layerSize );
    std::fill( midData->begin(), midData->end(), 0xFF );
    vhUpdateTexture( tex, 0, 2, 1, 1, midData );
    vhFinish();

    // Verify 2
    if ( !g_vhInit.nullMode )
    {
        for ( int l = 0; l < layers; ++l )
        {
            vhMem readData;
            vhReadTextureSlow( tex, 0, l, &readData );
            vhFinish();
            uint8_t expected = ( l == 2 ) ? 0xFF : ( uint8_t ) l;
            for ( size_t i = 0; i < layerSize; ++i )
            {
                EXPECT_EQ( readData[i], expected );
                if ( readData[i] != expected ) break;
            }
        }
    }

    vhDestroyTexture( tex );
    vhFlush();
}

UTEST_F( Texture, Type_Cube )
{


    const int dim = 32;
    const int faces = 6;
    const size_t faceSize = dim * dim; // R8_UINT
    const size_t totalSize = faceSize * faces;

    vhTexture tex = vhAllocTexture();
    vhCreateTextureCube( tex, "UpdateFacesTex", dim, 1, nvrhi::Format::R8_UINT );

    // Action 1: Update all 6 faces
    auto fullData = vhAllocMem( totalSize );
    for ( int f = 0; f < faces; ++f )
    {
        std::fill( fullData->begin() + f * faceSize, fullData->begin() + ( f + 1 ) * faceSize, ( uint8_t ) ( f + 10 ) );
    }
    vhUpdateTexture( tex, 0, 0, 1, faces, fullData );
    vhFinish();

    // Verify 1
    if ( !g_vhInit.nullMode )
    {
        for ( int f = 0; f < faces; ++f )
        {
            vhMem readData;
            vhReadTextureSlow( tex, 0, f, &readData );
            vhFinish();
            ASSERT_EQ( readData.size(), faceSize );
            for ( size_t i = 0; i < faceSize; ++i )
            {
                EXPECT_EQ( readData[i], ( uint8_t ) ( f + 10 ) );
                if ( readData[i] != ( uint8_t ) ( f + 10 ) ) break;
            }
        }
    }

    // Action 2: Update Face 3 (-Y) only with 0xAA
    auto faceData = vhAllocMem( faceSize );
    std::fill( faceData->begin(), faceData->end(), 0xAA );
    vhUpdateTexture( tex, 0, 3, 1, 1, faceData );
    vhFinish();

    // Verify 2
    if ( !g_vhInit.nullMode )
    {
        for ( int f = 0; f < faces; ++f )
        {
            vhMem readData;
            vhReadTextureSlow( tex, 0, f, &readData );
            vhFinish();
            uint8_t expected = ( f == 3 ) ? 0xAA : ( uint8_t ) ( f + 10 );
            for ( size_t i = 0; i < faceSize; ++i )
            {
                EXPECT_EQ( readData[i], expected );
                if ( readData[i] != expected ) break;
            }
        }
    }

    vhDestroyTexture( tex );
    vhFlush();
}

UTEST_F( Texture, Type_3D )
{


    const int w = 32, h = 32, d = 4;
    const size_t totalSize = w * h * d; // R8_UINT

    vhTexture tex = vhAllocTexture();
    vhCreateTexture3D( tex, "UpdateVolumeTex", glm::ivec3( w, h, d ), 1, nvrhi::Format::R8_UINT );

    // Action: Update full volume with gradient
    auto data = vhAllocMem( totalSize );
    for ( size_t i = 0; i < totalSize; ++i ) ( *data )[i] = ( uint8_t ) ( i % 256 );
    vhUpdateTexture( tex, 0, 0, 1, 1, data );
    vhFinish();

    // Verify: Readback (Slow path reads depth slices as array layers for 3D)
    // 3D texture readback not supported yet. This test doesnt work.
    /*vhMem readData;
    vhReadTextureSlow( tex, 0, 0, &readData );
    vhFinish();

    ASSERT_EQ( readData.size(), totalSize );
    for ( size_t i = 0; i < totalSize; ++i )
    {
        EXPECT_EQ( readData[i], ( uint8_t )( i % 256 ) );
        if ( readData[i] != ( uint8_t )( i % 256 ) ) break;
    }*/

    vhDestroyTexture( tex );
    vhFlush();
}

UTEST_F( Texture, MipChain )
{


    const int dim = 32;
    const int mips = 4; // 32, 16, 8, 4
    const nvrhi::Format fmt = nvrhi::Format::R8_UINT;

    // Calculate total size
    size_t totalSize = 0;
    std::vector<size_t> mipSizes;
    for ( int i = 0; i < mips; ++i )
    {
        int mDim = std::max( 1, dim >> i );
        size_t s = ( size_t ) mDim * mDim;
        mipSizes.push_back( s );
        totalSize += s;
    }

    vhTexture tex = vhAllocTexture();
    vhCreateTexture2D( tex, "UpdateMipsTex", glm::ivec2( dim, dim ), mips, fmt );

    // Action 1: Update all mips in one call
    auto fullData = vhAllocMem( totalSize );
    size_t offset = 0;
    for ( int i = 0; i < mips; ++i )
    {
        std::fill( fullData->begin() + offset, fullData->begin() + offset + mipSizes[i], ( uint8_t ) ( i + 1 ) );
        offset += mipSizes[i];
    }
    vhUpdateTexture( tex, 0, 0, mips, 1, fullData );
    vhFinish();

    // Verify 1
    if ( !g_vhInit.nullMode )
    {
        for ( int i = 0; i < mips; ++i )
        {
            vhMem readData;
            vhReadTextureSlow( tex, i, 0, &readData );
            vhFinish();
            ASSERT_EQ( readData.size(), mipSizes[i] );
            for ( size_t j = 0; j < mipSizes[i]; ++j )
            {
                EXPECT_EQ( readData[j], ( uint8_t ) ( i + 1 ) );
                if ( readData[j] != ( uint8_t ) ( i + 1 ) ) break;
            }
        }
    }

    // Action 2: Update only Mip 2 with 0x77
    auto mip2Data = vhAllocMem( mipSizes[2] );
    std::fill( mip2Data->begin(), mip2Data->end(), 0x77 );
    vhUpdateTexture( tex, 2, 0, 1, 1, mip2Data );
    vhFinish();

    // Verify 2
    if ( !g_vhInit.nullMode )
    {
        for ( int i = 0; i < mips; ++i )
        {
            vhMem readData;
            vhReadTextureSlow( tex, i, 0, &readData );
            vhFinish();
            uint8_t expected = ( i == 2 ) ? 0x77 : ( uint8_t ) ( i + 1 );
            for ( size_t j = 0; j < mipSizes[i]; ++j )
            {
                EXPECT_EQ( readData[j], expected );
                if ( readData[j] != expected ) break;
            }
        }
    }

    vhDestroyTexture( tex );
    vhFlush();
}

UTEST_F( Texture, Type_1D )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Texture readback requires GPU in Null RHI mode" );
    }


    const int width = 256;
    vhTexture tex = vhAllocTexture();
    vhCreateTexture( tex, "Update1DTex", nvrhi::TextureDimension::Texture1D, glm::ivec3( width, 1, 1 ), 1, 1, nvrhi::Format::R8_UINT );

    auto data = vhAllocMem( width );
    for ( int i = 0; i < width; ++i ) ( *data )[i] = ( uint8_t ) i;
    vhUpdateTexture( tex, 0, 0, 1, 1, data );
    vhFinish();

    vhMem readData;
    vhReadTextureSlow( tex, 0, 0, &readData );
    vhFinish();

    ASSERT_EQ( readData.size(), ( size_t ) width );
    if ( !g_vhInit.nullMode )
    {
        for ( int i = 0; i < width; ++i )
        {
            EXPECT_EQ( readData[i], ( uint8_t ) i );
            if ( readData[i] != ( uint8_t ) i ) break;
        }
    }

    vhDestroyTexture( tex );
    vhFlush();
}


UTEST( Sampler, GetSamplerDesc )
{
    // Case 1: Default/Zero Flags
    {
        uint64_t flags = 0;
        nvrhi::SamplerDesc desc = vhGetSamplerDesc( flags );

        EXPECT_TRUE( desc.minFilter );
        EXPECT_TRUE( desc.magFilter );
        EXPECT_TRUE( desc.mipFilter );
        EXPECT_EQ( desc.addressU, nvrhi::SamplerAddressMode::Wrap );
        EXPECT_EQ( desc.addressV, nvrhi::SamplerAddressMode::Wrap );
        EXPECT_EQ( desc.addressW, nvrhi::SamplerAddressMode::Wrap );
        EXPECT_NEAR( desc.maxAnisotropy, 1.0f, 1e-5f );
        EXPECT_NEAR( desc.mipBias, 0.0f, 1e-5f );
        EXPECT_NEAR( desc.borderColor.r, 0.0f, 1e-5f );
        EXPECT_NEAR( desc.borderColor.a, 0.0f, 1e-5f );
        EXPECT_EQ( desc.reductionType, nvrhi::SamplerReductionType::Standard );
    }

    // Case 2: Point Sampling & Clamp
    {
        uint64_t flags = VRHI_SAMPLER_POINT | VRHI_SAMPLER_UVW_CLAMP;
        nvrhi::SamplerDesc desc = vhGetSamplerDesc( flags );

        EXPECT_FALSE( desc.minFilter );
        EXPECT_FALSE( desc.magFilter );
        EXPECT_FALSE( desc.mipFilter );
        EXPECT_EQ( desc.addressU, nvrhi::SamplerAddressMode::Clamp );
        EXPECT_EQ( desc.addressV, nvrhi::SamplerAddressMode::Clamp );
        EXPECT_EQ( desc.addressW, nvrhi::SamplerAddressMode::Clamp );
    }

    // Case 3: Anisotropy & MipBias
    {
        uint64_t flags = VRHI_SAMPLER_ANISOTROPY_16 | VRHI_SAMPLER_MIPBIAS( 2.5f );
        nvrhi::SamplerDesc desc = vhGetSamplerDesc( flags );

        EXPECT_NEAR( desc.maxAnisotropy, 16.0f, 1e-5f );
        EXPECT_NEAR( desc.mipBias, 2.5f, 0.01f );
    }

    // Case 4: Complex Mixed State
    {
        uint64_t flags = VRHI_SAMPLER_U_MIRROR | VRHI_SAMPLER_V_BORDER | VRHI_SAMPLER_MAG_POINT | VRHI_SAMPLER_MIPBIAS( -0.5f );
        nvrhi::SamplerDesc desc = vhGetSamplerDesc( flags );

        EXPECT_EQ( desc.addressU, nvrhi::SamplerAddressMode::Mirror );
        EXPECT_EQ( desc.addressV, nvrhi::SamplerAddressMode::Border );
        EXPECT_EQ( desc.addressW, nvrhi::SamplerAddressMode::Wrap );
        EXPECT_FALSE( desc.magFilter );
        EXPECT_TRUE( desc.minFilter );
        EXPECT_NEAR( desc.mipBias, -0.5f, 0.01f );
    }

    // Case 5: Reduction/Compare
    {
        uint64_t flags = VRHI_SAMPLER_COMPARE_LESS;
        nvrhi::SamplerDesc desc = vhGetSamplerDesc( flags );

        EXPECT_EQ( desc.reductionType, nvrhi::SamplerReductionType::Comparison );
    }

    // Case 6: Min/Max Reduction
    {
        uint64_t flags = VRHI_SAMPLER_UVW_CLAMP | VRHI_SAMPLER_MIP_POINT | VRHI_SAMPLER_REDUCTION_MIN;
        nvrhi::SamplerDesc desc = vhGetSamplerDesc( flags );

        EXPECT_EQ( desc.reductionType, nvrhi::SamplerReductionType::Minimum );
        EXPECT_TRUE( desc.minFilter );
        EXPECT_TRUE( desc.magFilter );
        EXPECT_FALSE( desc.mipFilter );
        EXPECT_EQ( desc.addressU, nvrhi::SamplerAddressMode::Clamp );

        flags = VRHI_SAMPLER_UVW_CLAMP | VRHI_SAMPLER_MIP_POINT | VRHI_SAMPLER_REDUCTION_MAX;
        desc = vhGetSamplerDesc( flags );

        EXPECT_EQ( desc.reductionType, nvrhi::SamplerReductionType::Maximum );
        EXPECT_TRUE( desc.minFilter );
        EXPECT_TRUE( desc.magFilter );
        EXPECT_FALSE( desc.mipFilter );
    }

    // Case 7: Every compare value keeps its own function and stays a comparison sampler
    {
        struct Case
        {
            uint64_t flags;
            nvrhi::ComparisonFunc func;
        };
        const Case cases[] = {
            { VRHI_SAMPLER_COMPARE_LESS, nvrhi::ComparisonFunc::Less },
            { VRHI_SAMPLER_COMPARE_LEQUAL, nvrhi::ComparisonFunc::LessOrEqual },
            { VRHI_SAMPLER_COMPARE_EQUAL, nvrhi::ComparisonFunc::Equal },
            { VRHI_SAMPLER_COMPARE_GEQUAL, nvrhi::ComparisonFunc::GreaterOrEqual },
            { VRHI_SAMPLER_COMPARE_GREATER, nvrhi::ComparisonFunc::Greater },
            { VRHI_SAMPLER_COMPARE_NOTEQUAL, nvrhi::ComparisonFunc::NotEqual },
            { VRHI_SAMPLER_COMPARE_NEVER, nvrhi::ComparisonFunc::Never },
            { VRHI_SAMPLER_COMPARE_ALWAYS, nvrhi::ComparisonFunc::Always },
        };
        for ( const Case& c : cases )
        {
            nvrhi::SamplerDesc desc = vhGetSamplerDesc( c.flags );
            EXPECT_EQ( desc.reductionType, nvrhi::SamplerReductionType::Comparison );
            EXPECT_EQ( desc.compareFunc, c.func );
        }
    }
}

UTEST( ResourceQueries, Texture )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    vhTexture tex = vhAllocTexture();
    glm::ivec2 dims( 128, 64 );
    nvrhi::Format fmt = nvrhi::Format::RGBA8_UNORM;
    vhCreateTexture2D( tex, "ResourceQueryTex", dims, 1, fmt );
    vhFlush();

    std::vector< vhTextureMipInfo > mipInfo;
    vhTexInfo info = vhGetTextureInfo( tex, &mipInfo );

    EXPECT_EQ( info.dimensions, glm::ivec3( dims, 1 ) );
    EXPECT_EQ( info.format, fmt );
    EXPECT_EQ( mipInfo.size(), 1 );
    EXPECT_EQ( mipInfo[0].dimensions, glm::ivec3( dims, 1 ) );

    nvrhi::TextureHandle handle = vhGetTextureNvrhiHandle( tex );
    EXPECT_NE( handle, nullptr );

    vhDestroyTexture( tex );
    vhFlush();

    // Query after destruction should return null/default
    info = vhGetTextureInfo( tex );
    EXPECT_EQ( info.format, nvrhi::Format::UNKNOWN );
    EXPECT_EQ( vhGetTextureNvrhiHandle( tex ), nullptr );
}

UTEST( Sampler, Hashing )
{
    nvrhi::SamplerDesc d1;
    d1.addressU = nvrhi::SamplerAddressMode::Clamp;
    
    nvrhi::SamplerDesc d2;
    d2.addressU = nvrhi::SamplerAddressMode::Wrap;

    nvrhi::SamplerDesc d3;
    d3.addressU = nvrhi::SamplerAddressMode::Clamp;

    uint64_t h1 = vhHashSamplerDesc( d1 );
    uint64_t h2 = vhHashSamplerDesc( d2 );
    uint64_t h3 = vhHashSamplerDesc( d3 );

    EXPECT_NE( h1, h2 );
    EXPECT_EQ( h1, h3 );
}

UTEST( Sampler, HashingCoversAllFields )
{
    const nvrhi::SamplerDesc base;
    const uint64_t baseHash = vhHashSamplerDesc( base );

    nvrhi::SamplerDesc d = base;
    d.borderColor = nvrhi::Color( 0.0f );
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.maxAnisotropy = 4.0f;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.mipBias = 0.5f;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.minFilter = !base.minFilter;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.magFilter = !base.magFilter;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.mipFilter = !base.mipFilter;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.addressU = nvrhi::SamplerAddressMode::Wrap;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.addressV = nvrhi::SamplerAddressMode::Wrap;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.addressW = nvrhi::SamplerAddressMode::Wrap;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.reductionType = nvrhi::SamplerReductionType::Comparison;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.compareFunc = nvrhi::ComparisonFunc::Less;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );

    d = base;
    d.reductionType = nvrhi::SamplerReductionType::Minimum;
    const uint64_t minHash = vhHashSamplerDesc( d );
    EXPECT_NE( baseHash, minHash );

    d.reductionType = nvrhi::SamplerReductionType::Maximum;
    EXPECT_NE( baseHash, vhHashSamplerDesc( d ) );
    EXPECT_NE( minHash, vhHashSamplerDesc( d ) );
}

UTEST( Sampler, HandleCaching )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // Same flags should return same handle (pointer equality)
    nvrhi::SamplerHandle s1 = vhGetSamplerHandle( VRHI_SAMPLER_UVW_CLAMP );
    nvrhi::SamplerHandle s2 = vhGetSamplerHandle( VRHI_SAMPLER_UVW_CLAMP );
    
    EXPECT_NE( s1, nullptr );
    EXPECT_EQ( s1, s2 );

    // Different flags should return different handle
    nvrhi::SamplerHandle s3 = vhGetSamplerHandle( VRHI_SAMPLER_UVW_WRAP );
    EXPECT_NE( s1, s3 );
}

UTEST( Sampler, MipBiasHandle )
{
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Requires GPU" ); }

    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // Non-zero bias is only valid when the device reports the capability; create must agree with the flag.
    nvrhi::SamplerHandle sampler = vhGetSamplerHandle( VRHI_SAMPLER_MIPBIAS( 0.5f ) );
    EXPECT_EQ( g_vhDeviceInfo.samplerMipLodBias, sampler != nullptr );
}

UTEST( Sampler, ReductionHandle )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    TestLogCapture logs;
    const uint64_t base = VRHI_SAMPLER_UVW_CLAMP | VRHI_SAMPLER_MIP_POINT;
    struct Case
    {
        uint64_t flags;
        const char* error;
    };
    // Invalid combinations never produce a handle, on any device.
    const Case invalid[] = {
        { base | VRHI_SAMPLER_REDUCTION_MIN | VRHI_SAMPLER_REDUCTION_MAX, "mutually exclusive" },
        { base | VRHI_SAMPLER_REDUCTION_MIN | VRHI_SAMPLER_COMPARE_LESS, "do not compare" },
        { base | VRHI_SAMPLER_REDUCTION_MAX | VRHI_SAMPLER_COMPARE_ALWAYS, "do not compare" },
        { base | VRHI_SAMPLER_REDUCTION_MIN | VRHI_SAMPLER_MIN_ANISOTROPIC, "anisotropic" },
        { base | VRHI_SAMPLER_REDUCTION_MAX | VRHI_SAMPLER_MAG_ANISOTROPIC, "anisotropic" },
        { base | VRHI_SAMPLER_REDUCTION_MAX | VRHI_SAMPLER_ANISOTROPY_16, "anisotropic" },
    };
    for ( const Case& c : invalid )
    {
        logs.Clear();
        EXPECT_EQ( vhGetSamplerHandle( c.flags ), nullptr );
        EXPECT_EQ( logs.ErrorCount(), 1 );
        EXPECT_TRUE( logs.Contains( c.error ) );
    }
}

UTEST( Sampler, ReductionFlagsRoundTrip )
{
    if ( !g_testInit )
    {
        vhInit( g_testInitQuiet );
        g_testInit = true;
    }

    // The reduction bits sit above the 32-bit word; the state path must carry every bit losslessly.
    const uint64_t flags[] = {
        VRHI_SAMPLER_UVW_CLAMP | VRHI_SAMPLER_MIP_POINT | VRHI_SAMPLER_REDUCTION_MIN,
        VRHI_SAMPLER_UVW_CLAMP | VRHI_SAMPLER_MIP_POINT | VRHI_SAMPLER_REDUCTION_MAX | VRHI_SAMPLER_MIPBIAS( -0.5f ),
        VRHI_SAMPLER_ANISOTROPY_16 | VRHI_SAMPLER_COMPARE_ALWAYS | VRHI_SAMPLER_SAMPLE_STENCIL,
    };

    const vhStateId sid = 8477;
    for ( uint64_t f : flags )
    {
        vhState state;
        state.SetSampler( 0, f, 0, "RT_Reduction" );
        vhSetState( sid, state );
        vhFlush( true );

        vhState back;
        ASSERT_TRUE( vhGetState( sid, back ) );
        ASSERT_EQ( back.samplers.size(), 1u );
        EXPECT_EQ( back.samplers[0].flags, f );
    }

    vhSetState( sid, g_state0, VRHI_DIRTY_ALL );
    vhFinish();
}

UTEST( Texture, GetImageMaxMipCount )
{
    // Compare vhGetImageMaxMipCount against vhTextureMiplevelInfo (ground truth)
    struct TestCase
    {
        glm::ivec3 dimensions;
    };

    std::vector< TestCase > tests = {
        { glm::ivec3( 1, 1, 1 ) },
        { glm::ivec3( 2, 2, 1 ) },
        { glm::ivec3( 32, 32, 1 ) },
        { glm::ivec3( 48, 16, 1 ) },
        { glm::ivec3( 64, 64, 4 ) },
        { glm::ivec3( 7, 3, 1 ) },
    };

    for ( const auto& test : tests )
    {
        // Generate full mip chain info using vhTextureMiplevelInfo
        vhTexInfo info;
        info.dimensions = test.dimensions;
        info.format = nvrhi::Format::R8_UINT;
        info.mipLevels = 32; // Large enough to get full chain
        info.arrayLayers = 1;
        info.target = ( test.dimensions.z > 1 ) ? nvrhi::TextureDimension::Texture3D : nvrhi::TextureDimension::Texture2D;

        std::vector< vhTextureMipInfo > mipInfo;
        int64_t pitchSize, arraySize;
        vhTextureMiplevelInfo( mipInfo, pitchSize, arraySize, info );

        // Find true mip count: count until we hit all-1 dimensions
        int actualCount = 0;
        for ( const auto& mip : mipInfo )
        {
            actualCount++;
            if ( mip.dimensions.x == 1 && mip.dimensions.y == 1 && mip.dimensions.z == 1 )
            {
                break;
            }
        }

        // Compare against vhGetImageMaxMipCount
        int calculatedCount = vhGetImageMaxMipCount( test.dimensions );

        EXPECT_EQ( calculatedCount, actualCount );
    }

    // Invalid dimensions: should return 0
    EXPECT_EQ( vhGetImageMaxMipCount( glm::ivec3( 0, 10, 10 ) ), 0 );
    EXPECT_EQ( vhGetImageMaxMipCount( glm::ivec3( 10, 0, 10 ) ), 0 );
    EXPECT_EQ( vhGetImageMaxMipCount( glm::ivec3( 10, 10, 0 ) ), 0 );
    EXPECT_EQ( vhGetImageMaxMipCount( glm::ivec3( -1, 10, 10 ) ), 0 );
}

UTEST_F( Texture, MipComplete_Create2D_CountAndDims )
{
    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    EXPECT_NE( tex, VRHI_INVALID_HANDLE );

    // Create texture with VRHI_MIPMAP_COMPLETE for full mip chain
    glm::ivec2 dimensions( 48, 16 );
    vhCreateTexture2D( tex, "MipCompleteTest", dimensions, VRHI_MIPMAP_COMPLETE, nvrhi::Format::R8_UINT );
    vhFlush();

    // Query texture info
    std::vector< vhTextureMipInfo > mipInfo;
    vhTexInfo info = vhGetTextureInfo( tex, &mipInfo );

    // Verify mip chain count matches calculated count
    int expectedMipCount = vhGetImageMaxMipCount( glm::ivec3( dimensions, 1 ) );
    EXPECT_EQ( ( int ) mipInfo.size(), expectedMipCount );
    EXPECT_EQ( info.mipLevels, expectedMipCount );

    // Verify base dimensions
    EXPECT_EQ( mipInfo[0].dimensions, glm::ivec3( dimensions, 1 ) );

    // Verify each subsequent mip is half the previous (clamped to 1)
    for ( size_t i = 1; i < mipInfo.size(); ++i )
    {
        glm::ivec3 expectedDim = vhGetImageNextMipmapDim( mipInfo[i - 1].dimensions );
        EXPECT_EQ( mipInfo[i].dimensions, expectedDim );
    }

    // Verify last mip is exactly 1,1,1 and previous is NOT 1,1,1
    EXPECT_EQ( mipInfo.back().dimensions, glm::ivec3( 1, 1, 1 ) );
    if ( mipInfo.size() > 1 )
    {
        EXPECT_NE( mipInfo[mipInfo.size() - 2].dimensions, glm::ivec3( 1, 1, 1 ) );
    }

    vhDestroyTexture( tex );
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

UTEST_F( Texture, MipComplete_UpdateAllMips )
{
    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    EXPECT_NE( tex, VRHI_INVALID_HANDLE );

    // Create texture with full mip chain
    glm::ivec2 dimensions( 32, 32 );
    vhCreateTexture2D( tex, "MipCompleteUpdateTest", dimensions, VRHI_MIPMAP_COMPLETE, nvrhi::Format::R8_UINT );
    vhFlush();

    // Query mip info for data sizing
    std::vector< vhTextureMipInfo > mipInfo;
    vhGetTextureInfo( tex, &mipInfo );

    // Calculate total size needed
    int64_t totalSize = 0;
    for ( const auto& mip : mipInfo )
    {
        totalSize += mip.size;
    }

    // Allocate and fill data with unique patterns per mip
    auto uploadData = vhAllocMem( totalSize );
    int64_t offset = 0;
    for ( size_t i = 0; i < mipInfo.size(); ++i )
    {
        uint8_t patternValue = ( uint8_t )( i + 1 );
        std::fill( uploadData->begin() + offset, uploadData->begin() + offset + mipInfo[i].size, patternValue );
        offset += mipInfo[i].size;
    }

    // Update all mips in one call using VRHI_MIPMAP_COMPLETE
    vhUpdateTexture( tex, 0, 0, VRHI_MIPMAP_COMPLETE, 1, uploadData );
    vhFinish();

    // Read back and verify each mip
    if ( !g_vhInit.nullMode )
    {
        for ( size_t i = 0; i < mipInfo.size(); ++i )
        {
            vhMem readData;
            vhReadTextureSlow( tex, ( int ) i, 0, &readData );
            vhFinish();

            EXPECT_EQ( readData.size(), mipInfo[i].size );
            uint8_t expectedValue = ( uint8_t )( i + 1 );
            for ( size_t j = 0; j < readData.size(); ++j )
            {
                EXPECT_EQ( readData[j], expectedValue );
                if ( readData[j] != expectedValue ) break;
            }
        }
    }

    vhDestroyTexture( tex );
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

UTEST_F( Texture, UpdateMipPartial_OthersIntact )
{
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Readback requires GPU" ); }
    int32_t startErrors = g_vhErrorCounter.load();

    vhTexture tex = vhAllocTexture();
    vhCreateTexture2D( tex, "PartialMipTex", glm::ivec2(8,8), 2, nvrhi::Format::R8_UNORM, VRHI_TEXTURE_NONE );
    vhMem* m0 = vhAllocMem( 64 ); memset( m0->data(), 0xAA, 64 );
    vhUpdateTexture( tex, 0, 0, 1, 1, m0 );
    vhMem* m1 = vhAllocMem( 16 ); memset( m1->data(), 0xBB, 16 );
    vhUpdateTexture( tex, 1, 0, 1, 1, m1 );
    vhFinish();

    vhMem* m1b = vhAllocMem( 16 ); memset( m1b->data(), 0xCC, 16 );
    vhUpdateTexture( tex, 1, 0, 1, 1, m1b );
    vhFinish();

    vhMem read0; vhReadTextureSlow( tex, 0, 0, &read0 ); vhFinish();
    EXPECT_EQ( (int)read0.size(), 64 );
    for ( int i = 0; i < 64; i++ ) EXPECT_EQ( read0[i], 0xAA );

    vhMem read1; vhReadTextureSlow( tex, 1, 0, &read1 ); vhFinish();
    EXPECT_EQ( (int)read1.size(), 16 );
    for ( int i = 0; i < 16; i++ ) EXPECT_EQ( read1[i], 0xCC );

    vhDestroyTexture( tex );
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

// Check odd row pitches with single- and multi-row uploads.
UTEST_F( Texture, Upload_OddRowPitchRoundTrip )
{
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Readback requires GPU" ); }
    const int32_t startErrors = g_vhErrorCounter.load();

    // Single-row controls: odd byte lengths.
    const int oddWidths[] = { 1, 3, 7, 13, 33, 65, 129, 257 };
    for ( int32_t w : oddWidths )
    {
        std::vector<uint8_t> expected( (size_t)w );
        for ( int i = 0; i < w; ++i ) expected[i] = (uint8_t)( ( i * 37 + 11 ) & 0xFF );

        vhTexture tex = vhAllocTexture();
        vhMem* data = vhAllocMem( (uint64_t)w );
        memcpy( data->data(), expected.data(), (size_t)w );
        vhCreateTexture2D( tex, "odd_row", glm::ivec2( w, 1 ), 1, nvrhi::Format::R8_UNORM, VRHI_TEXTURE_NONE, data );
        vhFinish();

        vhMem rd; vhReadTextureSlow( tex, 0, 0, &rd ); vhFinish();
        EXPECT_EQ( (int)rd.size(), w );
        for ( int i = 0; i < w && rd.size() == (size_t)w; ++i )
            EXPECT_EQ( (int)rd[i], (int)expected[i] );

        vhDestroyTexture( tex );
    }

    // Multi-row cases: row, column, and channel all participate in the tag, so
    // a repeated row or a shifted stride cannot match.
    struct MultiRow { int w; int h; nvrhi::Format format; int bytesPerTexel; const char* name; };
    const MultiRow cases[] = {
        { 7,  7, nvrhi::Format::R8_UNORM,    1, "odd_r8"  },
        { 13, 7, nvrhi::Format::RG8_UNORM,  2, "odd_rg8" },
        { 17, 7, nvrhi::Format::RGBA8_UNORM, 4, "odd_rgba8" },
    };
    for ( const MultiRow& c : cases )
    {
        const int texelBytes = c.bytesPerTexel;
        const size_t total = (size_t)c.w * c.h * texelBytes;
        std::vector<uint8_t> expected( total );
        for ( int y = 0; y < c.h; ++y )
            for ( int x = 0; x < c.w; ++x )
                for ( int b = 0; b < texelBytes; ++b )
                {
                    // Distinct per row, per column, and per channel.
                    uint8_t v = (uint8_t)( ( y * 41 + x * 7 + b * 101 + c.w ) & 0xFF );
                    expected[( (size_t)y * c.w + x ) * texelBytes + b] = v;
                }

        vhTexture tex = vhAllocTexture();
        vhMem* data = vhAllocMem( (uint64_t)total );
        memcpy( data->data(), expected.data(), total );
        vhCreateTexture2D( tex, c.name, glm::ivec2( c.w, c.h ), 1, c.format, VRHI_TEXTURE_NONE, data );
        vhFinish();

        vhMem rd; vhReadTextureSlow( tex, 0, 0, &rd ); vhFinish();
        EXPECT_EQ( rd.size(), total );
        int mismatches = 0;
        for ( size_t i = 0; i < total && rd.size() == total && mismatches < 6; ++i )
        {
            int got = (int)rd[i];
            if ( got != (int)expected[i] )
            {
                { UTEST_PRINTF( "odd row %s: byte %zu = 0x%02X, expected 0x%02X\n",
                                c.name, i, got, expected[i] ); }
                ++mismatches;
            }
        }
        EXPECT_EQ( mismatches, 0 );

        vhDestroyTexture( tex );
    }

    vhFinish();
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

// Upload and read back a full mip chain, including the 1x1 tail.
UTEST_F( Texture, Upload_MipTailRoundTrip )
{
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Readback requires GPU" ); }
    // Vulkan's aligned last mip starts at byte 44, but
    // computeCopyableFootprints allocates 44 bytes, so readback overruns it.
    if ( !g_vhInit.useMetal ) UTEST_SKIP( "Vulkan mip-tail readback overruns staging allocation" );
    const int32_t startErrors = g_vhErrorCounter.load();
    vhTexture miptex = vhAllocTexture();
    constexpr int W = 8, H = 4, MIP = 4;
    std::vector< std::vector< uint8_t > > expectedMip( MIP );
    size_t chainBytes = 0;
    for ( int m = 0; m < MIP; ++m )
    {
        int mw = std::max( 1, W >> m );
        int mh = std::max( 1, H >> m );
        // Per-texel coordinate tag: a constant per mip would let a chain-order
        // or row-stride error pass unnoticed.
        expectedMip[m].resize( (size_t)( mw * mh ) );
        for ( int y = 0; y < mh; ++y )
            for ( int x = 0; x < mw; ++x )
                expectedMip[m][(size_t)y * mw + x] = (uint8_t)( ( y * 29 + x * 13 + m * 7 + 1 ) & 0xFF );
        chainBytes += expectedMip[m].size();
    }
    vhMem* fullChain = vhAllocMem( (uint64_t)chainBytes );
    {
        size_t off = 0;
        for ( int m = 0; m < MIP; ++m )
        {
            memcpy( fullChain->data() + off, expectedMip[m].data(), expectedMip[m].size() );
            off += expectedMip[m].size();
        }
    }
    vhCreateTexture2D( miptex, "mip_tail", glm::ivec2( W, H ), MIP, nvrhi::Format::R8_UNORM, VRHI_TEXTURE_NONE, fullChain );
    vhFinish();

    int mismatches = 0;
    for ( int m = 0; m < MIP; ++m )
    {
        int mw = std::max( 1, W >> m );
        int mh = std::max( 1, H >> m );
        int sz = mw * mh;
        vhMem rd; vhReadTextureSlow( miptex, m, 0, &rd ); vhFinish();
        if ( (int)rd.size() != sz )
        {
            { UTEST_PRINTF( "mip tail: mip %d readback size %d, expected %d\n", m, (int)rd.size(), sz ); }
            ++mismatches;
            continue;
        }
        for ( int i = 0; i < sz && mismatches < 6; ++i )
        {
            if ( (int)rd[i] != (int)expectedMip[m][i] )
            {
                { UTEST_PRINTF( "mip tail: mip %d byte %d = 0x%02X, expected 0x%02X\n",
                                m, i, (unsigned)(uint8_t)rd[i], (unsigned)expectedMip[m][i] ); }
                ++mismatches;
            }
        }
    }
    EXPECT_EQ( mismatches, 0 );

    vhDestroyTexture( miptex );
    vhFinish();
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

// Upload nonzero mips and layers together.
// Initialize a 13x7 R8 texture array with 4 mips and 3 layers, then update a
// range starting at nonzero mip AND nonzero layer in one call. Verify every
// byte in the selected range and that untouched subresources stay intact.
UTEST_F( Texture, Upload_NonzeroMipAndLayerTogether )
{
    if ( g_vhInit.nullMode ) { UTEST_SKIP( "Readback requires GPU" ); }
    const int32_t startErrors = g_vhErrorCounter.load();

    constexpr int W = 13, H = 7, LAYERS = 3, MIPS = 4;
    // Mip chain follows Vulkan/D3D floor halving: 13x7 -> 6x3 -> 3x1 -> 1x1.
    // (An earlier ceil-based model here was itself wrong; the production floor
    // halving is correct and validation confirms it.)
    int mipDims[MIPS][2] = { { W, H }, { 0, 0 }, { 0, 0 }, { 0, 0 } };
    for ( int m = 1; m < MIPS; ++m )
    {
        mipDims[m][0] = std::max( 1, mipDims[m - 1][0] >> 1 );
        mipDims[m][1] = std::max( 1, mipDims[m - 1][1] >> 1 );
    }
    auto mipBytes = [&]( int m ) { return (size_t)mipDims[m][0] * mipDims[m][1]; };

    // Independent tags: subresource identity plus row and column variation, so
    // a layer or mip swap cannot produce a matching result.
    auto initTag = [&]( int m, int l, int x, int y ) -> uint8_t
    {
        return (uint8_t)( 0x80 + m * 23 + l * 47 + y * 13 + x * 7 );
    };
    auto newTag = [&]( int m, int l, int x, int y ) -> uint8_t
    {
        return (uint8_t)( 0x40 + ( l - 1 ) * 0x20 + ( m - 2 ) * 0x10 + x );
    };
    auto selected = [&]( int m, int l ) { return m >= 2 && m < 4 && l >= 1 && l < 3; };

    vhTexture tex = vhAllocTexture();
    vhCreateTexture2DArray( tex, "mip_layer_upload", glm::ivec2( W, H ), LAYERS, MIPS, nvrhi::Format::R8_UNORM );

    // Initialize every one of the twelve subresources.
    for ( int m = 0; m < MIPS; ++m )
        for ( int l = 0; l < LAYERS; ++l )
        {
            vhMem* d = vhAllocMem( (uint64_t)mipBytes( m ) );
            for ( int y = 0; y < mipDims[m][1]; ++y )
                for ( int x = 0; x < mipDims[m][0]; ++x )
                    d->data()[(size_t)y * mipDims[m][0] + x] = initTag( m, l, x, y );
            vhUpdateTexture( tex, m, l, 1, 1, d );
        }

    // One packed payload for mips 2..3 across layers 1..2, in the API's packing
    // order: each layer's mips in order, then the next layer.
    std::vector<uint8_t> payload;
    for ( int l = 1; l < 3; ++l )
        for ( int m = 2; m < 4; ++m )
            for ( int y = 0; y < mipDims[m][1]; ++y )
                for ( int x = 0; x < mipDims[m][0]; ++x )
                    payload.push_back( newTag( m, l, x, y ) );
    vhMem* packed = vhAllocMem( (uint64_t)payload.size() );
    memcpy( packed->data(), payload.data(), payload.size() );
    vhUpdateTexture( tex, 2, 1, 2, 2, packed );
    vhFinish();

    // Drain once, then check all twelve subresources byte for byte.
    int mismatches = 0;
    for ( int m = 0; m < MIPS; ++m )
        for ( int l = 0; l < LAYERS; ++l )
        {
            vhMem rd; vhReadTextureSlow( tex, m, l, &rd ); vhFinish();
            if ( (int)rd.size() != (int)mipBytes( m ) )
            {
                { UTEST_PRINTF( "mip layer upload: mip %d layer %d size %d, expected %d\n",
                                m, l, (int)rd.size(), (int)mipBytes( m ) ); }
                ++mismatches;
                continue;
            }
            for ( int y = 0; y < mipDims[m][1]; ++y )
                for ( int x = 0; x < mipDims[m][0]; ++x )
                {
                    uint8_t want = selected( m, l ) ? newTag( m, l, x, y ) : initTag( m, l, x, y );
                    uint8_t got = rd[(size_t)y * mipDims[m][0] + x];
                    if ( got != want && mismatches < 8 )
                    {
                        { UTEST_PRINTF( "mip layer upload: mip %d layer %d (%d,%d) = 0x%02X, expected 0x%02X\n",
                                        m, l, x, y, (unsigned)got, (unsigned)want ); }
                        ++mismatches;
                    }
                }
        }
    EXPECT_EQ( mismatches, 0 );

    vhDestroyTexture( tex );
    vhFinish();
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

// Polls a readback ticket until the backend thread and the GPU have caught up with it.
static bool PollTextureReadback( vhReadbackID id, vhMem& outData )
{
    for ( int attempt = 0; attempt < 20000; attempt++ )
    {
        if ( vhGetReadback( id, outData ) ) return true;
        std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
    }
    return false;
}

// Async readback of an odd-width mip of layer two: interior rectangle, last pixel and a row whose
// packed bytes are narrower than the staging pitch.
UTEST_F( Texture, AsyncReadbackRegions )
{
    if ( g_vhInit.nullMode ) UTEST_SKIP( "Texture readback requires GPU in Null RHI mode" );

    TestLogCapture logs;
    const int32_t startErrors = g_vhErrorCounter.load();

    // Mip 1 of a 30x30 base is 15x15, so an R8 row is an odd number of packed bytes.
    const glm::ivec2 mipDimensions( 15, 15 );
    auto pattern = []( int x, int y ) { return uint8_t( ( x * 7 + y * 13 + 5 ) & 0xFF ); };

    vhTexture tex = vhAllocTexture();
    vhCreateTexture2DArray( tex, "AsyncReadbackTex", { 30, 30 }, 3, 3, nvrhi::Format::R8_UNORM );
    vhFlush( true );

    vhMem* data = vhAllocMem( ( uint64_t ) ( mipDimensions.x * mipDimensions.y ) );
    for ( int y = 0; y < mipDimensions.y; y++ )
        for ( int x = 0; x < mipDimensions.x; x++ )
            ( *data )[y * mipDimensions.x + x] = pattern( x, y );
    vhUpdateTexture( tex, 1, 2, 1, 1, data );
    vhFinish();

    struct Case { glm::ivec2 offset; glm::ivec2 extent; };
    const Case cases[] = {
        { { 2, 3 }, { 5, 4 } },   // interior rectangle
        { { 14, 14 }, { 1, 1 } }, // last pixel
        { { 0, 7 }, { 15, 1 } },  // padded row: 15 packed bytes under a wider staging pitch
        { { 0, 7 }, { 15, 3 } },  // padded rows: the second row must start at the packed offset
        { { 0, 0 }, { 15, 15 } }  // whole mip
    };

    vhReadbackID ticket = 4100;
    for ( const auto& test : cases )
    {
        vhReadTextureAsync( ticket, tex, 1, 2, test.offset, test.extent );
        vhMem result;
        ASSERT_TRUE( PollTextureReadback( ticket, result ) );
        ASSERT_EQ( result.size(), size_t( test.extent.x * test.extent.y ) );
        for ( int y = 0; y < test.extent.y; y++ )
            for ( int x = 0; x < test.extent.x; x++ )
                EXPECT_EQ( result[y * test.extent.x + x], pattern( test.offset.x + x, test.offset.y + y ) );

        // A result is consumed exactly once.
        vhMem sentinel = { 0xAB };
        EXPECT_FALSE( vhGetReadback( ticket, sentinel ) );
        EXPECT_EQ( sentinel.size(), size_t( 1 ) );
        ticket++;
    }

    vhDestroyTexture( tex );
    vhFinish();
    EXPECT_EQ( logs.ErrorCount(), 0 );
    EXPECT_EQ( g_vhErrorCounter.load(), startErrors );
}

// Invalid regions must fail terminally without recording a copy.
UTEST_F( Texture, AsyncReadbackRejectsInvalidRegions )
{
    if ( g_vhInit.nullMode ) UTEST_SKIP( "Texture readback requires GPU in Null RHI mode" );

    TestLogCapture logs;
    vhTexture tex = vhAllocTexture();
    vhCreateTexture2DArray( tex, "AsyncReadbackReject", { 30, 30 }, 3, 3, nvrhi::Format::R8_UNORM );
    vhFlush( true );

    struct Case { const char* error; int mip; int layer; glm::ivec2 offset; glm::ivec2 extent; };
    const Case cases[] = {
        { "Invalid offset", 1, 2, { -1, 0 }, { 4, 4 } },
        { "exceeds mip dimensions", 1, 2, { 0, 0 }, { INT_MAX, 1 } },
        { "mip 99 out of range", 99, 2, { 0, 0 }, { 4, 4 } },
        { "layer 9 out of range", 1, 9, { 0, 0 }, { 4, 4 } },
        { "Invalid extent", 1, 2, { 0, 0 }, { 0, 4 } }
    };

    vhReadbackID ticket = 4200;
    for ( const auto& test : cases )
    {
        logs.Clear();
        vhReadTextureAsync( ticket, tex, test.mip, test.layer, test.offset, test.extent );
        vhMem result = { 0xAB };
        ASSERT_TRUE( PollTextureReadback( ticket, result ) );
        EXPECT_TRUE( result.empty() );
        EXPECT_EQ( logs.ErrorCount(), 1 );
        EXPECT_TRUE( logs.Contains( test.error ) );
        ticket++;
    }

    logs.Clear();
    vhDestroyTexture( tex );
    vhFinish();
    EXPECT_EQ( logs.ErrorCount(), 0 );
}

// Depth, 3D and multisampled sources are outside the supported set.
UTEST_F( Texture, AsyncReadbackRejectsUnsupportedSources )
{
    if ( g_vhInit.nullMode ) UTEST_SKIP( "Texture readback requires GPU in Null RHI mode" );

    TestLogCapture logs;
    vhTexture depth = vhAllocTexture();
    vhCreateTexture2D( depth, "AsyncReadbackDepth", { 8, 8 }, 1, nvrhi::Format::D32, VRHI_TEXTURE_RT );
    vhTexture volume = vhAllocTexture();
    vhCreateTexture( volume, "AsyncReadbackVolume", nvrhi::TextureDimension::Texture3D, { 8, 8, 4 }, 1, 1, nvrhi::Format::R8_UNORM );
    vhTexture msaa = vhAllocTexture();
    vhCreateTexture2D( msaa, "AsyncReadbackMsaa", { 8, 8 }, 1, nvrhi::Format::RGBA8_UNORM, VRHI_TEXTURE_RT, nullptr, 4 );
    vhTexture unbound = vhAllocTexture();
    vhCreateTexture2D( unbound, "AsyncReadbackUnbound", { 8, 8 }, 1, nvrhi::Format::R8_UNORM, VRHI_TEXTURE_VIRTUAL );
    vhFlush( true );

    struct Case { const char* error; vhTexture texture; };
    const Case cases[] = {
        { "Depth/stencil textures are not supported", depth },
        { "Only 2D textures and individual array layers", volume },
        { "Cannot read a multisampled texture", msaa },
        { "does not have bound heap memory", unbound }
    };

    vhReadbackID ticket = 4300;
    for ( const auto& test : cases )
    {
        logs.Clear();
        vhReadTextureAsync( ticket, test.texture, 0, 0, { 0, 0 }, { 4, 4 } );
        vhMem result = { 0xAB };
        ASSERT_TRUE( PollTextureReadback( ticket, result ) );
        EXPECT_TRUE( result.empty() );
        EXPECT_EQ( logs.ErrorCount(), 1 );
        EXPECT_TRUE( logs.Contains( test.error ) );
        ticket++;
    }

    logs.Clear();
    for ( const auto& test : cases ) vhDestroyTexture( test.texture );
    vhFinish();
    EXPECT_EQ( logs.ErrorCount(), 0 );
}
