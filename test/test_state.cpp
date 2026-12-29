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
#include <vrhi.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>

extern bool g_testInit;
extern bool g_testInitQuiet;
extern std::atomic<int32_t> g_vhErrorCounter;
extern std::atomic<uint64_t> g_vhDrawCallsAccumulator;

struct State {};

UTEST_F_SETUP( State )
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

UTEST_F_TEARDOWN( State )
{
    vhEndMarker();
}

UTEST( Translate, VertexAttribute )
{
    vhVertexLayoutDef def;
    def.format = nvrhi::Format::RGB32_FLOAT;
    def.location = 5;
    def.offset = 12;
    def.isInstanced = false;

    nvrhi::VertexAttributeDesc attr = vhTranslateVertexAttribute( def, 2 );

    EXPECT_EQ( attr.format, nvrhi::Format::RGB32_FLOAT );
    EXPECT_STREQ( attr.name.c_str(), "ATTR5" );
    EXPECT_EQ( attr.bufferIndex, 2 );
    EXPECT_EQ( attr.offset, 12 );
    EXPECT_EQ( attr.elementStride, 0 ); // Default
    EXPECT_FALSE( attr.isInstanced );
}

UTEST( Translate, VertexAttributeInstanced )
{
    vhVertexLayoutDef def;
    def.format = nvrhi::Format::RGBA32_FLOAT;
    def.location = 7;
    def.offset = 64;
    def.isInstanced = true;

    nvrhi::VertexAttributeDesc attr = vhTranslateVertexAttribute( def, 1 );

    EXPECT_EQ( attr.format, nvrhi::Format::RGBA32_FLOAT );
    EXPECT_STREQ( attr.name.c_str(), "ATTR7" );
    EXPECT_EQ( attr.bufferIndex, 1 );
    EXPECT_EQ( attr.offset, 64 );
    EXPECT_EQ( attr.elementStride, 0 ); // Default
    EXPECT_TRUE( attr.isInstanced ); // Was always FALSE before fix
}

UTEST( State, DrawColorActionFlags )
{
    TestEnsureShutdown();
    g_vhCmdArena.Init();
    TestLogCapture log;
    const auto drawsBefore = g_vhDrawCallsAccumulator.load();

    auto fnCheckDraw = [&]( uint32_t flags )
    {
        void* queued = nullptr;
        ASSERT_TRUE( g_vhCmds.try_dequeue( queued ) );
        const auto* cmd = static_cast< VIDL_vhDrawCommonInternal* >( queued );
        EXPECT_EQ( cmd->MAGIC, VIDL_vhDrawCommonInternal::kMagic );
        EXPECT_EQ( cmd->flags, flags );
        EXPECT_EQ( cmd->state, vhStateId( 42 ) );
        EXPECT_EQ( cmd->vertexCount, 3u );
        EXPECT_EQ( cmd->instanceCount, 5u );
        EXPECT_EQ( cmd->startVertexLocation, 1u );
        EXPECT_EQ( cmd->startIndexLocation, 0u );
        EXPECT_EQ( cmd->startInstanceLocation, 2u );
        EXPECT_EQ( cmd->drawCount, 0u );
        vhCmdRelease( cmd );
    };

    vhDraw( 42, 3, 5, 1, 2 );
    fnCheckDraw( 0 );
    vhDraw( 42, 3, 5, 1, 2, 0 );
    fnCheckDraw( 0 );
    const uint32_t actions = VRHI_DRAW_CLEAR_COLOR_LOAD | VRHI_DRAW_DISCARD_COLOR_STORE;
    vhDraw( 42, 3, 5, 1, 2, actions );
    fnCheckDraw( actions );

    const uint32_t invalid[] = {
        VRHI_DRAW_CLEAR_COLOR_LOAD | VRHI_DRAW_DISCARD_COLOR_LOAD,
        VRHI_DRAW_INDEXED, VRHI_DRAW_INDIRECT, VRHI_DRAW_INDIRECT_COUNT,
        VRHI_DRAW_CLEAR_COLOR_LOAD | VRHI_DRAW_INDEXED, 1u << 31
    };
    for ( uint32_t flags : invalid ) vhDraw( 42, 3, 5, 1, 2, flags );

    void* queued = nullptr;
    while ( g_vhCmds.try_dequeue( queued ) )
    {
        EXPECT_TRUE_MSG( false, "Rejected draw was enqueued" );
        vhCmdRelease( static_cast< VIDL_vhDrawCommonInternal* >( queued ) );
    }
    EXPECT_EQ( log.ErrorCount(), ( int ) std::size( invalid ) );
    EXPECT_EQ( g_vhDrawCallsAccumulator.load() - drawsBefore, 15u );
    g_vhCmdArena.Shutdown();
}

UTEST_F( State, MultipleSlots )
{


    vhState state1 = {}, state2 = {};
    state1.SetViewRect( glm::vec4( 0, 0, 100, 100 ) );
    state2.SetViewRect( glm::vec4( 0, 0, 200, 200 ) );

    vhStateId id1 = 10, id2 = 20;
    vhSetState( id1, state1 );
    vhSetState( id2, state2 );
    vhFlush();

    vhState r1 = {}, r2 = {};
    ASSERT_TRUE( vhGetState( id1, r1 ) );
    ASSERT_TRUE( vhGetState( id2, r2 ) );

    EXPECT_EQ( r1.viewRect, state1.viewRect );
    EXPECT_EQ( r2.viewRect, state2.viewRect );

    vhState s;
    vhGetState( id1, s.DirtyAll() );
    vhGetState( id2, s.DirtyAll() );
}

UTEST_F( State, InvalidId )
{


    vhState state = {};
    vhStateId nonExistent = 999999;

    // GetState should return false for non-existent ID
    ASSERT_FALSE( vhGetState( nonExistent, state ) );
}

UTEST_F( State, BasicSetGet )
{


    vhState state = {};
    state.SetViewRect( glm::vec4( 0, 0, 1280, 720 ) )
        .SetViewTransform( glm::mat4( 1.0f ), glm::mat4( 2.0f ) )
        .SetWorldTransform( glm::mat4( 3.0f ), 1 );

    vhStateId id = 1;
    ASSERT_TRUE( vhSetState( id, state ) );
    vhFlush(); // Wait for command to process

    vhState retrieved = {};
    ASSERT_TRUE( vhGetState( id, retrieved ) );

    EXPECT_EQ( retrieved.viewRect, state.viewRect );
    EXPECT_EQ( retrieved.viewMatrix, state.viewMatrix );
    EXPECT_EQ( retrieved.projMatrix, state.projMatrix );
    ASSERT_GT( retrieved.worldMatrix.size(), 0 );
    EXPECT_EQ( retrieved.worldMatrix[0], state.worldMatrix[0] );

    vhState s;
    vhSetState( id, s.DirtyAll() );
}

UTEST_F( State, Attachments )
{
    vhState state = {};
    vhState::RenderTarget rt;
    rt.texture = 101;
    rt.mipLevel = 1;

    std::vector< vhState::RenderTarget > colours = { rt };
    vhState::RenderTarget depth;
    depth.texture = 201;

    state.SetAttachments( colours, depth );

    vhStateId id = 500;
    ASSERT_TRUE( vhSetState( id, state ) );
    vhFlush();

    vhState retrieved = {};
    ASSERT_TRUE( vhGetState( id, retrieved ) );

    ASSERT_EQ( retrieved.colourAttachment.size(), ( size_t ) 1 );
    EXPECT_EQ( retrieved.colourAttachment[0].texture, 101u );
    EXPECT_EQ( retrieved.colourAttachment[0].mipLevel, 1u );
    EXPECT_EQ( retrieved.depthAttachment.texture, 201u );

    vhState s;
    vhSetState( id, s.DirtyAll() );
}

UTEST_F( State, Extensions )
{
    // Test 1: Dirty Flags for Vertex/Index
    {
        vhState state;
        state.SetVertexBuffer( 1, 0 );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_VERTEX_INDEX, VRHI_DIRTY_VERTEX_INDEX );
        state.dirty = 0;
        state.SetIndexBuffer( 2 );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_VERTEX_INDEX, VRHI_DIRTY_VERTEX_INDEX );
    }

    // Test 2: Dirty Flags for Textures/Samplers
    {
        vhState state;
        state.SetTextures( {} );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_TEXTURE_SAMPLERS, VRHI_DIRTY_TEXTURE_SAMPLERS );
        state.dirty = 0;
        state.SetSamplers( {} );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_TEXTURE_SAMPLERS, VRHI_DIRTY_TEXTURE_SAMPLERS );
    }

    // Test 3: Dirty Flags for Buffers
    {
        vhState state;
        state.SetBuffers( {} );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_BUFFERS, VRHI_DIRTY_BUFFERS );
    }

    // Test 4: Dirty Flags for Constants
    {
        vhState state;
        state.SetConstants( {} );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_CONSTANTS, VRHI_DIRTY_CONSTANTS );
    }

    // Test 5: Dirty Flags for PushConstants
    {
        vhState state;
        state.SetPushConstants( glm::vec4( 1.0f ) );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_PUSH_CONSTANTS, VRHI_DIRTY_PUSH_CONSTANTS );
    }

    // Test 6: Dirty Flags for Program
    {
        vhState state;
        state.SetProgram( { 777 } );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_PROGRAM, VRHI_DIRTY_PROGRAM );
    }

    // Test 7: Dirty Flags for Uniforms
    {
        vhState state;
        state.SetUniforms( {} );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_UNIFORMS, VRHI_DIRTY_UNIFORMS );
    }
}

UTEST_F( State, BackendPropagation )
{


    vhStateId id = 123;
    vhState state;

    // Set some state
    state.SetPushConstants( glm::vec4( 1.1f, 2.2f, 3.3f, 4.4f ) );

    vhState::TextureBinding tex;
    tex.name = "PropTex";
    tex.slot = 3;
    tex.texture = 101;
    state.SetTextures( { tex } );

    vhSetState( id, state );
    vhFlush();

    // Verify backend state
    vhState backendState;
    EXPECT_TRUE( vhGetState( id, backendState ) );

    EXPECT_NEAR( backendState.pushConstants.x, 1.1f, 0.001f );
    EXPECT_NEAR( backendState.pushConstants.y, 2.2f, 0.001f );
    EXPECT_NEAR( backendState.pushConstants.z, 3.3f, 0.001f );
    EXPECT_NEAR( backendState.pushConstants.w, 4.4f, 0.001f );

    ASSERT_EQ( backendState.textures.size(), 1u );
    EXPECT_STREQ( backendState.textures[0].name, "PropTex" );
    EXPECT_EQ( backendState.textures[0].slot, 3 );
    EXPECT_EQ( backendState.textures[0].texture, 101u );

    // Verify it doesn't bleed to other states
    vhState otherState;
    EXPECT_FALSE( vhGetState( 999999, otherState ) );

    vhState s;
    vhSetState( id, s.DirtyAll() );
}

UTEST_F( State, IndividualAccessors )
{
    vhState state;

    // Texture with auto-resize
    {
        vhState::TextureBinding tex;
        tex.name = "ResizeTex";
        tex.slot = 10;
        state.SetTexture( 5, tex ); // Index 5, so size should be 6

        EXPECT_EQ( state.textures.size(), 6u );
        EXPECT_STREQ( state.textures[5].name, "ResizeTex" );
        EXPECT_EQ( state.textures[5].slot, 10 );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_TEXTURE_SAMPLERS, VRHI_DIRTY_TEXTURE_SAMPLERS );

        // Get with resize
        state.GetTexture( 8 ); // Index 8, size -> 9
        EXPECT_EQ( state.textures.size(), 9u );
    }

    // Sampler with auto-resize
    {
        vhState::SamplerDefinition samp;
        samp.slot = 20;
        state.SetSampler( 3, samp );

        EXPECT_EQ( state.samplers.size(), 4u );
        EXPECT_EQ( state.samplers[3].slot, 20 );

        state.GetSampler( 6 );
        EXPECT_EQ( state.samplers.size(), 7u );
    }

    // Buffer with auto-resize
    {
        vhState::BufferBinding buf;
        buf.slot = 30;
        state.SetBuffer( 4, buf );

        EXPECT_EQ( state.buffers.size(), 5u );
        EXPECT_EQ( state.buffers[4].slot, 30 );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_BUFFERS, VRHI_DIRTY_BUFFERS );

        state.GetBuffer( 5 );
        EXPECT_EQ( state.buffers.size(), 6u );
    }

    // Constant with auto-resize
    {
        vhState::ConstantBufferValue c;
        c.name = "ConstBuf";
        state.SetConstant( 2, c );

        EXPECT_EQ( state.constants.size(), 3u );
        EXPECT_STREQ( state.constants[2].name, "ConstBuf" );
        EXPECT_EQ( state.dirty & VRHI_DIRTY_CONSTANTS, VRHI_DIRTY_CONSTANTS );

        state.GetConstant( 4 );
        EXPECT_EQ( state.constants.size(), 5u );
    }
}

UTEST_F( State, IndividualAttachments )
{
    vhState state;

    // Set color attachment at index 2 (forces resize)
    state.SetColourAttachment( 2, 101, 1, 2, nvrhi::Format::RGBA8_UNORM, true );

    EXPECT_EQ( state.colourAttachment.size(), 3u );
    EXPECT_EQ( state.colourAttachment[2].texture, 101u );
    EXPECT_EQ( state.colourAttachment[2].mipLevel, 1u );
    EXPECT_EQ( state.colourAttachment[2].arrayLayer, 2u );
    EXPECT_EQ( state.colourAttachment[2].formatOverride, nvrhi::Format::RGBA8_UNORM );
    EXPECT_TRUE( state.colourAttachment[2].readOnly );
    EXPECT_EQ( ( state.dirty & VRHI_DIRTY_ATTACHMENTS ), VRHI_DIRTY_ATTACHMENTS );

    // Reset dirty and check depth
    state.dirty = 0;
    state.SetDepthAttachment( 201, 0, 0, nvrhi::Format::D32, false );

    EXPECT_EQ( state.depthAttachment.texture, 201u );
    EXPECT_EQ( state.depthAttachment.formatOverride, nvrhi::Format::D32 );
    EXPECT_EQ( ( state.dirty & VRHI_DIRTY_ATTACHMENTS ), VRHI_DIRTY_ATTACHMENTS );
}

UTEST_F( State, ClearBindings )
{
    vhState state;
    state.dirty = 0;

    state.SetVertexBuffer( 1, 0 );
    state.SetVertexBuffer( 2, 1 );
    EXPECT_EQ( state.vertexBindings.size(), 2u );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_VERTEX_INDEX, VRHI_DIRTY_VERTEX_INDEX );

    state.dirty = 0;
    state.ClearVertexBindings();
    EXPECT_EQ( state.vertexBindings.size(), 0u );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_VERTEX_INDEX, VRHI_DIRTY_VERTEX_INDEX );

    state.dirty = 0;
    state.SetVertexBuffer( 1, 0 );
    state.SetTexture( 0, 10 );
    state.SetBuffer( 0, 20 );
    state.SetConstant( 0, "Test", nullptr, 0 );
    EXPECT_EQ( state.vertexBindings.size(), 1u );
    EXPECT_EQ( state.textures.size(), 1u );
    EXPECT_EQ( state.buffers.size(), 1u );
    EXPECT_EQ( state.constants.size(), 1u );

    state.dirty = 0;
    state.ClearAllBindings();
    EXPECT_EQ( state.vertexBindings.size(), 0u );
    EXPECT_EQ( state.textures.size(), 0u );
    EXPECT_EQ( state.buffers.size(), 0u );
    EXPECT_EQ( state.constants.size(), 0u );
    
    EXPECT_EQ( state.dirty & VRHI_DIRTY_VERTEX_INDEX, VRHI_DIRTY_VERTEX_INDEX );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_TEXTURE_SAMPLERS, VRHI_DIRTY_TEXTURE_SAMPLERS );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_BUFFERS, VRHI_DIRTY_BUFFERS );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_CONSTANTS, VRHI_DIRTY_CONSTANTS );
}

UTEST_F( State, DebugFlags )
{
    vhState state;
    state.SetDebugFlags( VRHI_STATE_DEBUG_LOG_MISSING_BINDINGS );

    vhStateId id = 600;
    ASSERT_TRUE( vhSetState( id, state ) );
    vhFlush();

    vhState retrieved = {};
    ASSERT_TRUE( vhGetState( id, retrieved ) );
    EXPECT_EQ( retrieved.debugFlags, VRHI_STATE_DEBUG_LOG_MISSING_BINDINGS );

    vhState s;
    vhSetState( id, s.DirtyAll() );
}

UTEST_F( State, Hashing_GraphicsPipeline )
{
    nvrhi::GraphicsPipelineDesc desc;
    desc.primType = nvrhi::PrimitiveType::TriangleList;
    nvrhi::FramebufferInfo fbInfo;

    // 1. Stability
    uint64_t hash1 = vhHashGraphicsPipeline( desc, fbInfo );
    uint64_t hash2 = vhHashGraphicsPipeline( desc, fbInfo );
    EXPECT_EQ( hash1, hash2 );

    // 2. Sensitivity (RenderState - Blend)
    desc.renderState.blendState.targets[0].blendEnable = true;
    uint64_t hash3 = vhHashGraphicsPipeline( desc, fbInfo );
    EXPECT_NE( hash1, hash3 );

    // 3. Sensitivity (RenderState - Raster)
    desc.renderState.rasterState.cullMode = nvrhi::RasterCullMode::Front;
    uint64_t hash4 = vhHashGraphicsPipeline( desc, fbInfo );
    EXPECT_NE( hash3, hash4 );

    // 4. Sensitivity (Framebuffer)
    fbInfo.sampleCount = 4;
    uint64_t hash5 = vhHashGraphicsPipeline( desc, fbInfo );
    EXPECT_NE( hash4, hash5 );
}

UTEST_F( State, Hashing_ComputePipeline )
{
    nvrhi::ComputePipelineDesc desc;

    // 1. Stability
    uint64_t h1 = vhHashComputePipeline( desc );
    uint64_t h2 = vhHashComputePipeline( desc );
    EXPECT_EQ( h1, h2 );
}

UTEST_F( State, Hashing_BindingLayout )
{
    nvrhi::BindingLayoutDesc desc1;
    desc1.visibility = nvrhi::ShaderType::AllGraphics;
    desc1.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
    desc1.addItem( nvrhi::BindingLayoutItem::ConstantBuffer( 1 ) );

    nvrhi::BindingLayoutDesc desc2 = desc1; // Same

    nvrhi::BindingLayoutDesc desc3; // Diff
    desc3.visibility = nvrhi::ShaderType::Compute;
    desc3.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );

    uint64_t h1 = vhHashBindingLayout( desc1 );
    uint64_t h2 = vhHashBindingLayout( desc2 );
    uint64_t h3 = vhHashBindingLayout( desc3 );

    EXPECT_NE( h1, 0 );
    EXPECT_EQ( h1, h2 );
    EXPECT_NE( h1, h3 );

    // Test ordering sensitivity
    nvrhi::BindingLayoutDesc desc4;
    desc4.visibility = nvrhi::ShaderType::AllGraphics;
    desc4.addItem( nvrhi::BindingLayoutItem::ConstantBuffer( 1 ) ); // Swapped order
    desc4.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );

    uint64_t h4 = vhHashBindingLayout( desc4 );
    EXPECT_NE( h1, h4 );
}

UTEST_F( State, Hashing_InputLayout )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Input layout hashing differentiation not testable in Null RHI mode" );
    }

    nvrhi::VertexAttributeDesc attr1;
    attr1.name = "POSITION";
    attr1.format = nvrhi::Format::RGB32_FLOAT;
    attr1.bufferIndex = 0;
    attr1.elementStride = 12;

    nvrhi::VertexAttributeDesc attr2;
    attr2.name = "TEXCOORD";
    attr2.format = nvrhi::Format::RG32_FLOAT;
    attr2.bufferIndex = 1;
    attr2.elementStride = 8;

    std::vector<nvrhi::VertexAttributeDesc> attrs1 = { attr1, attr2 };
    nvrhi::InputLayoutHandle layout1;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout1 = g_vhDevice->createInputLayout( attrs1.data(), ( uint32_t ) attrs1.size() );
    }

    std::vector<nvrhi::VertexAttributeDesc> attrs2 = { attr1, attr2 };
    nvrhi::InputLayoutHandle layout2;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout2 = g_vhDevice->createInputLayout( attrs2.data(), ( uint32_t ) attrs2.size() );
    }

    std::vector<nvrhi::VertexAttributeDesc> attrs3 = { attr2, attr1 };
    nvrhi::InputLayoutHandle layout3;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout3 = g_vhDevice->createInputLayout( attrs3.data(), ( uint32_t ) attrs3.size() );
    }

    ASSERT_NE( layout1, nullptr );
    ASSERT_NE( layout2, nullptr );
    ASSERT_NE( layout3, nullptr );

    uint64_t h1 = vhHashInputLayout( layout1 );
    uint64_t h2 = vhHashInputLayout( layout2 );
    uint64_t h3 = vhHashInputLayout( layout3 );

    EXPECT_NE( h1, 0 );
    EXPECT_EQ( h1, h2 );
    EXPECT_NE( h1, h3 );

    vhFinish();

    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layout1 = nullptr;
        layout2 = nullptr;
        layout3 = nullptr;
    }
}

UTEST_F( State, Hashing_BindingSet_Basics )
{


    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::All;
    layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
    nvrhi::BindingLayoutHandle layout;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout = g_vhDevice->createBindingLayout( layoutDesc );
    }

    nvrhi::BindingSetDesc desc;
    desc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, nullptr ) );

    // Consistency check
    uint64_t h1 = vhHashBindingSet( desc, layout );
    uint64_t h2 = vhHashBindingSet( desc, layout );
    EXPECT_EQ( h1, h2 );

    // Layout dependency check
    nvrhi::BindingLayoutDesc layoutDesc2;
    layoutDesc2.visibility = nvrhi::ShaderType::All;
    layoutDesc2.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );
    nvrhi::BindingLayoutHandle layout2;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout2 = g_vhDevice->createBindingLayout( layoutDesc2 );
    }
    uint64_t h3 = vhHashBindingSet( desc, layout2 );
    EXPECT_NE( h1, h3 );

    // Liveness dependency check
    nvrhi::BindingSetDesc desc2 = desc;
    desc2.trackLiveness = !desc.trackLiveness;
    uint64_t h4 = vhHashBindingSet( desc2, layout );
    EXPECT_NE( h1, h4 );

    vhFlush();
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layout = nullptr;
        layout2 = nullptr;
    }
}

UTEST_F( State, Hashing_BindingSet_Differentiation )
{


    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::All;
    layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
    nvrhi::BindingLayoutHandle layout;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout = g_vhDevice->createBindingLayout( layoutDesc );
    }

    nvrhi::BindingSetDesc baseDesc;
    baseDesc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, nullptr ) );
    uint64_t baseHash = vhHashBindingSet( baseDesc, layout );

    // Check slot differentiation
    {
        nvrhi::BindingSetDesc desc = baseDesc;
        desc.bindings[0].slot = 1;
        EXPECT_NE( baseHash, vhHashBindingSet( desc, layout ) );
    }

    // Check type differentiation
    {
        nvrhi::BindingSetDesc desc = baseDesc;
        desc.bindings[0].type = nvrhi::ResourceType::Texture_UAV;
        EXPECT_NE( baseHash, vhHashBindingSet( desc, layout ) );
    }

    // Check resource handle differentiation
    {
        nvrhi::BindingSetDesc desc = baseDesc;
        desc.bindings[0].resourceHandle = ( nvrhi::ITexture* ) 0x12345678;
        EXPECT_NE( baseHash, vhHashBindingSet( desc, layout ) );
    }

    vhFlush();
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layout = nullptr;
    }
}

UTEST_F( State, Hashing_BindingSet_ViewParameters )
{


    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::All;
    layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
    nvrhi::BindingLayoutHandle layout;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout = g_vhDevice->createBindingLayout( layoutDesc );
    }

    // Handle is NULL: view parameters should NOT change the hash
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, nullptr ) );
        uint64_t nullHandleHash = vhHashBindingSet( desc, layout );

        desc.bindings[0].format = nvrhi::Format::RGBA32_FLOAT;
        EXPECT_EQ( nullHandleHash, vhHashBindingSet( desc, layout ) );

        desc.bindings[0].dimension = nvrhi::TextureDimension::TextureCube;
        EXPECT_EQ( nullHandleHash, vhHashBindingSet( desc, layout ) );

        desc.bindings[0].subresources.baseMipLevel = 5;
        EXPECT_EQ( nullHandleHash, vhHashBindingSet( desc, layout ) );
    }

    // Handle is NON-NULL: view parameters SHOULD change the hash
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* ) 0xDEADBEEFull ) );
        uint64_t validHandleHash = vhHashBindingSet( desc, layout );

        // Check format impact
        desc.bindings[0].format = nvrhi::Format::RGBA32_FLOAT;
        uint64_t fmtHash = vhHashBindingSet( desc, layout );
        EXPECT_NE( validHandleHash, fmtHash );

        // Check dimension impact
        desc.bindings[0].dimension = nvrhi::TextureDimension::TextureCube;
        uint64_t dimHash = vhHashBindingSet( desc, layout );
        EXPECT_NE( fmtHash, dimHash );

        // Check subresource impact
        desc.bindings[0].subresources.baseMipLevel = 5;
        uint64_t mipHash = vhHashBindingSet( desc, layout );
        EXPECT_NE( dimHash, mipHash );

        desc.bindings[0].subresources.numMipLevels = 2;
        EXPECT_NE( mipHash, vhHashBindingSet( desc, layout ) );
    }

    vhFlush();
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layout = nullptr;
    }
}

UTEST_F( State, Hashing_BindingSet_ArrayElement )
{


    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::All;
    layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
    nvrhi::BindingLayoutHandle layout;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout = g_vhDevice->createBindingLayout( layoutDesc );
    }

    nvrhi::BindingSetDesc desc;
    desc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, nullptr ) );

    desc.bindings[0].arrayElement = 0;
    uint64_t h0 = vhHashBindingSet( desc, layout );

    desc.bindings[0].arrayElement = 1;
    uint64_t h1 = vhHashBindingSet( desc, layout );

    EXPECT_NE( h0, h1 );

    vhFlush();

    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layout = nullptr;
    }
}

UTEST_F( State, Hashing_BindingSet_RawData )
{


    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::All;
    layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
    nvrhi::BindingLayoutHandle layout;
    {
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layout = g_vhDevice->createBindingLayout( layoutDesc );
    }

    nvrhi::BindingSetDesc desc;
    desc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* ) 0x1 ) );

    // Verify rawData[0] impact
    desc.bindings[0].rawData[0] = 100;
    uint64_t h0 = vhHashBindingSet( desc, layout );

    desc.bindings[0].rawData[0] = 200;
    uint64_t h1 = vhHashBindingSet( desc, layout );
    EXPECT_NE( h0, h1 );

    // Verify rawData[1] impact
    desc.bindings[0].rawData[1] = 500;
    uint64_t h2 = vhHashBindingSet( desc, layout );
    EXPECT_NE( h1, h2 );

    vhFlush();
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layout = nullptr;
    }
}

UTEST_F( State, Debug_LayoutDiffCheck )
{
    if ( g_vhInit.nullMode )
    {
        UTEST_SKIP( "Layout diff check validation not testable in Null RHI mode" );
    }

    // Create a simple buffer for binding
    nvrhi::BufferHandle buffer;
    {
        nvrhi::BufferDesc bufDesc;
        bufDesc.byteSize = 256;
        bufDesc.isConstantBuffer = true;
        bufDesc.debugName = "TestCB";
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        buffer = g_vhDevice->createBuffer( bufDesc );
    }
    ASSERT_NE( buffer, nullptr );

    // Create Layout A (ConstantBuffer at Slot 0)
    nvrhi::BindingLayoutHandle layoutA;
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::All;
        desc.addItem( nvrhi::BindingLayoutItem::ConstantBuffer( 0 ) );
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layoutA = g_vhDevice->createBindingLayout( desc );
    }
    ASSERT_NE( layoutA, nullptr );

    // Create Layout B (Texture_SRV at Slot 0)
    nvrhi::BindingLayoutHandle layoutB;
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::All;
        desc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        layoutB = g_vhDevice->createBindingLayout( desc );
    }
    ASSERT_NE( layoutB, nullptr );

    // Create Binding Set A (Matches Layout A)
    nvrhi::BindingSetHandle setA;
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem( nvrhi::BindingSetItem::ConstantBuffer( 0, buffer ) );
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        setA = g_vhDevice->createBindingSet( desc, layoutA );
    }
    ASSERT_NE( setA, nullptr );

    // Test 1: Perfect Match
    {
        nvrhi::BindingLayoutVector layouts;
        layouts.push_back( layoutA );
        nvrhi::BindingSetVector sets;
        sets.push_back( setA );
        EXPECT_TRUE( vhDebugLayoutDiffCheck( layouts, sets ) );
    }

    // Test 2: Count Mismatch
    {
        nvrhi::BindingLayoutVector layouts;
        layouts.push_back( layoutA );
        layouts.push_back( layoutB ); // 2 layouts
        nvrhi::BindingSetVector sets;
        sets.push_back( setA ); // 1 set
        EXPECT_FALSE( vhDebugLayoutDiffCheck( layouts, sets ) );
    }

    // Test 3: Type Mismatch (Layout B wants Texture, Set A has ConstantBuffer)
    {
        nvrhi::BindingLayoutVector layouts;
        layouts.push_back( layoutB );
        nvrhi::BindingSetVector sets;
        sets.push_back( setA );
        EXPECT_FALSE( vhDebugLayoutDiffCheck( layouts, sets ) );
    }

    // Test 4: Create Binding Set Null (Matches Layout A slots, but null resource)
    nvrhi::BindingSetHandle setNull;
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem( nvrhi::BindingSetItem::ConstantBuffer( 0, nullptr ) );
        std::lock_guard<std::mutex> lock( g_nvRHIStateMutex );
        setNull = g_vhDevice->createBindingSet( desc, layoutA );
    }
    
    if ( setNull )
    {
        nvrhi::BindingLayoutVector layouts;
        layouts.push_back( layoutA );
        nvrhi::BindingSetVector sets;
        sets.push_back( setNull );
        EXPECT_FALSE( vhDebugLayoutDiffCheck( layouts, sets ) );
        
        {
             std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
             setNull = nullptr;
        }
    }

    vhFinish();
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        layoutA = nullptr;
        layoutB = nullptr;
        setA = nullptr;
        buffer = nullptr;
    }
}

UTEST_F( State, MissingFieldsCheck )
{
    vhStateId id = 888;
    vhState state = {};

    // Blend Constant Colour
    state.SetBlendConstColor( glm::vec4( 0.1f, 0.2f, 0.3f, 0.4f ) );
    
    // View Depth Range
    state.SetViewDepthRange( 0.2f, 0.8f );

    // Shading Rate
    // Note: We use flags because testing images requires valid texture handles
    state.SetShadingRate( VRHI_VRS_2X2 | ( VRHI_VRS_COMBINER_MIN << 4 ) );

    // Only the buffer ID is stored; the buffer need not exist.
    vhBuffer dummyBuf = 9999; 
    state.SetIndirectParams( dummyBuf, 128 );

    // Apply state
    vhSetState( id, state );
    vhFlush();

    // Retrieve state from backend
    vhState ret = {};
    ASSERT_TRUE( vhGetState( id, ret ) );

    // Checks
    // Blend Constant
    EXPECT_NEAR( ret.blendConstantColor.r, 0.1f, 0.0001f );
    EXPECT_NEAR( ret.blendConstantColor.g, 0.2f, 0.0001f );
    EXPECT_NEAR( ret.blendConstantColor.b, 0.3f, 0.0001f );
    EXPECT_NEAR( ret.blendConstantColor.a, 0.4f, 0.0001f );

    // View Depth Range
    EXPECT_NEAR( ret.viewDepthRange.x, 0.2f, 0.0001f );
    EXPECT_NEAR( ret.viewDepthRange.y, 0.8f, 0.0001f );

    // Shading Rate
    EXPECT_EQ( ret.shadingRateFlags, state.shadingRateFlags );

    // Indirect Params
    EXPECT_EQ( ret.indirectParams.buffer, dummyBuf );
    EXPECT_EQ( ret.indirectParams.byteOffset, 128u );

    vhState s;
    vhSetState( id, s.DirtyAll() );
}

UTEST_F( State, BlendTargetsRoundTrip )
{
    const vhStateId id = 889;
    vhState state;
    state.SetStateFlags( VRHI_STATE_WRITE_MASK | VRHI_STATE_BLEND_ALPHA )
         .SetBlendTarget( 2, VRHI_STATE_BLEND_ONE, VRHI_STATE_BLEND_ZERO, VRHI_STATE_BLEND_EQUATION_MAX );
    vhSetState( id, state );
    vhFlush();

    vhState result;
    ASSERT_TRUE( vhGetState( id, result ) );
    EXPECT_EQ( result.stateFlags, state.stateFlags );
    EXPECT_EQ( result.blendTargets, state.blendTargets );

    state.DisableBlendTarget( 2 );
    vhSetState( id, state );
    vhFlush();
    ASSERT_TRUE( vhGetState( id, result ) );
    EXPECT_EQ( result.blendTargets, state.blendTargets );

    state.ClearBlendTargets();
    vhSetState( id, state );
    vhFlush();
    ASSERT_TRUE( vhGetState( id, result ) );
    EXPECT_EQ( result.blendTargets, UINT64_MAX );
    EXPECT_EQ( result.stateFlags, state.stateFlags );

    vhState reset;
    vhSetState( id, reset.DirtyAll() );
}

UTEST_F( State, HelperExpansion )
{
    vhState state;

    // Test SetUniform
    glm::vec4 udata[2] = { glm::vec4( 1.0f ), glm::vec4( 2.0f ) };
    state.SetUniform( 0, "MyUniform", udata, 2 );
    EXPECT_EQ( state.uniforms.size(), 1u );
    EXPECT_STREQ( state.uniforms[0].name, "MyUniform" );
    EXPECT_EQ( state.uniforms[0].data.size(), 2u );
    EXPECT_EQ( state.uniforms[0].data[0], udata[0] );
    EXPECT_EQ( state.uniforms[0].data[1], udata[1] );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_UNIFORMS, VRHI_DIRTY_UNIFORMS );

    // Test SetConstant
    glm::vec4 cdata = glm::vec4( 3.0f );
    state.dirty = 0;
    state.SetConstant( 1, "MyConstant", &cdata, 1 );
    EXPECT_EQ( state.constants.size(), 2u );
    EXPECT_STREQ( state.constants[1].name, "MyConstant" );
    EXPECT_EQ( state.constants[1].data.size(), 1u );
    EXPECT_EQ( state.constants[1].data[0], cdata );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_CONSTANTS, VRHI_DIRTY_CONSTANTS );

    // Test SetTexture
    state.dirty = 0;
    state.SetTexture( 0, 101, 5, "MyTexture", true );
    EXPECT_EQ( state.textures.size(), 1u );
    EXPECT_EQ( state.textures[0].texture, 101u );
    EXPECT_EQ( state.textures[0].slot, 5 );
    EXPECT_STREQ( state.textures[0].name, "MyTexture" );
    EXPECT_TRUE( state.textures[0].computeUAV );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_TEXTURE_SAMPLERS, VRHI_DIRTY_TEXTURE_SAMPLERS );

    // Test SetBuffer
    state.dirty = 0;
    state.SetBuffer( 1, 202, 3, "MyBuffer", 128, 256, false );
    EXPECT_EQ( state.buffers.size(), 2u );
    EXPECT_EQ( state.buffers[1].buffer, 202u );
    EXPECT_EQ( state.buffers[1].slot, 3 );
    EXPECT_STREQ( state.buffers[1].name, "MyBuffer" );
    EXPECT_EQ( state.buffers[1].byteOffset, 128u );
    EXPECT_EQ( state.buffers[1].byteSize, 256u );
    EXPECT_FALSE( state.buffers[1].computeUAV );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_BUFFERS, VRHI_DIRTY_BUFFERS );

    // Test SetSampler
    state.dirty = 0;
    state.SetSampler( 2, 0x1234, 7, "MySampler" );
    EXPECT_EQ( state.samplers.size(), 3u );
    EXPECT_EQ( state.samplers[2].flags, 0x1234u );
    EXPECT_EQ( state.samplers[2].slot, 7 );
    EXPECT_STREQ( state.samplers[2].name, "MySampler" );
    EXPECT_EQ( state.dirty & VRHI_DIRTY_TEXTURE_SAMPLERS, VRHI_DIRTY_TEXTURE_SAMPLERS );
}

// Regression: arena-backed VIDL setters must round-trip non-empty -> empty -> non-empty
// payloads through vhFlush() without UB on null/empty spans, and the backend must
// observe the full transition for every collection-typed field.
UTEST_F( State, ArenaSetters_EmptyRoundtrip )
{
    const vhStateId id = 4242;

    // ---- Populated pass.
    {
        vhState s;

        vhState::TextureBinding tex;
        tex.name = "RT_T"; tex.slot = 0; tex.texture = 1;
        s.SetTextures( { tex } );

        s.SetSampler( 0, 0xCAFEu, 0, "RT_S" );

        vhState::BufferBinding buf;
        buf.name = "RT_B"; buf.slot = 0; buf.buffer = 2;
        s.SetBuffers( { buf } );

        s.SetWorldTransform( glm::mat4( 1.0f ), 1 );

        const glm::vec4 u = glm::vec4( 7, 8, 9, 10 );
        s.SetUniform( 0, "RT_U", &u, 1 );

        const glm::vec4 c = glm::vec4( 1, 2, 3, 4 );
        s.SetConstant( 0, "RT_C", &c, 1 );

        vhSetState( id, s );
        vhFlush();

        vhState back;
        ASSERT_TRUE( vhGetState( id, back ) );
        ASSERT_EQ( back.textures.size(), 1u );
        EXPECT_STREQ( back.textures[0].name, "RT_T" );
        ASSERT_EQ( back.samplers.size(), 1u );
        EXPECT_EQ( back.samplers[0].flags, 0xCAFEu );
        ASSERT_EQ( back.buffers.size(), 1u );
        EXPECT_STREQ( back.buffers[0].name, "RT_B" );
        ASSERT_EQ( back.worldMatrix.size(), 1u );
        ASSERT_EQ( back.uniforms.size(), 1u );
        ASSERT_EQ( back.uniforms[0].data.size(), 1u );
        EXPECT_NEAR( back.uniforms[0].data[0].x, 7.0f, 0.001f );
        ASSERT_EQ( back.constants.size(), 1u );
        ASSERT_EQ( back.constants[0].data.size(), 1u );
    }

    // ---- Empty pass: must not crash and must clear backend state.
    {
        vhState s;
        s.SetTextures( {} );
        s.SetSamplers( {} );
        s.SetBuffers( {} );
        s.worldMatrix.clear(); s.dirty |= VRHI_DIRTY_WORLD;
        s.SetUniforms( {} );
        s.SetConstants( {} );
        s.SetAttachments( {}, vhState::RenderTarget{} );

        vhSetState( id, s );
        vhFlush();

        vhState back;
        ASSERT_TRUE( vhGetState( id, back ) );
        EXPECT_EQ( back.textures.size(), 0u );
        EXPECT_EQ( back.samplers.size(), 0u );
        EXPECT_EQ( back.buffers.size(), 0u );
        EXPECT_EQ( back.worldMatrix.size(), 0u );
        EXPECT_EQ( back.uniforms.size(), 0u );
        EXPECT_EQ( back.constants.size(), 0u );
        EXPECT_EQ( back.colourAttachment.size(), 0u );
    }

    // ---- Re-populate to confirm storage stayed live and reusable.
    {
        vhState s;
        const glm::vec4 u0 = glm::vec4( 1, 0, 0, 0 );
        const glm::vec4 u1 = glm::vec4( 0, 1, 0, 0 );
        s.SetUniform( 0, "RT_U2a", &u0, 1 );
        s.SetUniform( 1, "RT_U2b", &u1, 1 );
        vhSetState( id, s );
        vhFlush();

        vhState back;
        ASSERT_TRUE( vhGetState( id, back ) );
        ASSERT_EQ( back.uniforms.size(), 2u );
        EXPECT_STREQ( back.uniforms[0].name, "RT_U2a" );
        EXPECT_STREQ( back.uniforms[1].name, "RT_U2b" );
    }

    vhState clean;
    vhSetState( id, clean.DirtyAll() );
}
