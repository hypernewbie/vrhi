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

#include "vrhi_backend.h"

// ------------ Async Readback ------------

vhBackendReadback* vhCmdBackendState::BE_BeginReadback( vhReadbackID id, const char* debugName )
{
    auto [it, inserted] = backendReadbacks.try_emplace( id );
    if ( !inserted )
    {
        VRHI_ERR( "%s(): Readback ID %llu is already outstanding!\n", debugName, id );
        return nullptr;
    }

    // The command holds backendMutex. Until submission succeeds, any early return leaves a failed ticket.
    it->second = std::make_unique< vhBackendReadback >();
    return it->second.get();
}

bool vhCmdBackendState::BE_SubmitReadback_DeviceStateLocked( nvrhi::IEventQuery* query )
{
    // One partial submission, not a queue drain. Only Handle_vhFlushInternal advances the rings.
    const uint64_t instance = vhCmdListFlush_DeviceStateLocked( nvrhi::CommandQueue::Graphics );
    BE_InvalidateGfxCache();
    if ( !instance ) return false;

    g_vhDevice->setEventQuery( query, nvrhi::CommandQueue::Graphics );
    return true;
}

static bool vhVerifyTextureReadbackSource( const vhBackendTexture* btex, const VIDL_vhReadTextureAsync* cmd )
{
    if ( !btex || !btex->handle )
    {
        VRHI_ERR( "vhReadTextureAsync(): Texture %d not found!\n", cmd->texture );
        return false;
    }
    if ( btex->permanentStateAssigned )
    {
        VRHI_ERR( "vhReadTextureAsync(): Texture %d has a permanent descriptor-table state!\n", cmd->texture );
        return false;
    }
    if ( ( btex->flags & VRHI_TEXTURE_VIRTUAL ) != 0 && !btex->heap )
    {
        VRHI_ERR( "vhReadTextureAsync(): Texture %d does not have bound heap memory!\n", cmd->texture );
        return false;
    }
    return vhVerifyReadbackTexture( btex->handle->getDesc(), btex->mipInfo, cmd->mip, cmd->layer, cmd->offset, cmd->extent, "vhReadTextureAsync" );
}

void vhCmdBackendState::BE_ReadTextureAsync( const vhBackendTexture* btex, const VIDL_vhReadTextureAsync* cmd )
{
    auto* entry = BE_BeginReadback( cmd->id, "vhReadTextureAsync" );
    if ( !entry || !vhVerifyTextureReadbackSource( btex, cmd ) ) return;

    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    if ( !BE_FlushTransientBuffers_DeviceStateLocked() ) return;
    vhBackendReadback pending;
    if ( !pending.RecordTexture_DeviceStateLocked( btex->handle, cmd ) ) return;
    if ( BE_SubmitReadback_DeviceStateLocked( pending.query ) ) *entry = std::move( pending );
}

void vhCmdBackendState::BE_ReadBufferAsync( const vhBackendBuffer* bbuf, const VIDL_vhReadBufferAsync* cmd )
{
    auto* entry = BE_BeginReadback( cmd->id, "vhReadBufferAsync" );
    if ( !entry ) return;
    if ( !bbuf || !bbuf->handle )
    {
        VRHI_ERR( "vhReadBufferAsync(): Buffer %d not found!\n", cmd->buffer );
        return;
    }
    if ( bbuf->desc.isVirtual && !bbuf->heap )
    {
        VRHI_ERR( "vhReadBufferAsync(): Buffer %d does not have bound heap memory!\n", cmd->buffer );
        return;
    }
    uint64_t size = 0;
    if ( !vhVerifyReadbackBuffer( bbuf->desc, cmd->offset, cmd->size, size, "vhReadBufferAsync" ) ) return;

    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    if ( !BE_FlushTransientBuffers_DeviceStateLocked() ) return;
    vhBackendReadback pending;
    if ( !pending.RecordBuffer_DeviceStateLocked( bbuf->handle, cmd->offset, size ) ) return;
    if ( BE_SubmitReadback_DeviceStateLocked( pending.query ) ) *entry = std::move( pending );
}

bool vhBackendReadback::RecordTexture_DeviceStateLocked( nvrhi::ITexture* source, const VIDL_vhReadTextureAsync* cmd )
{
    // Only inherit the format. The staging texture has one 2D mip and one layer.
    nvrhi::TextureDesc stagingDesc;
    stagingDesc.format = source->getDesc().format;
    stagingDesc.width = ( uint32_t ) cmd->extent.x;
    stagingDesc.height = ( uint32_t ) cmd->extent.y;
    stagingDesc.keepInitialState = true;
    stagingDesc.initialState = nvrhi::ResourceStates::CopyDest;
    stagingDesc.debugName = "VRHI Async Readback Staging Texture";

    nvrhi::TextureSlice dstSlice;
    dstSlice.setSize( stagingDesc.width, stagingDesc.height, 1 );
    nvrhi::TextureSlice srcSlice = dstSlice;
    srcSlice.mipLevel = ( nvrhi::MipLevel ) cmd->mip;
    srcSlice.arraySlice = ( nvrhi::ArraySlice ) cmd->layer;
    srcSlice.setOrigin( ( uint32_t ) cmd->offset.x, ( uint32_t ) cmd->offset.y );

    stagingTexture = g_vhDevice->createStagingTexture( stagingDesc, nvrhi::CpuAccessMode::Read );
    if ( !stagingTexture ) return false;
    query = g_vhDevice->createEventQuery();
    if ( !query ) return false;

    auto cmdlist = vhCmdListGet_DeviceStateLocked( nvrhi::CommandQueue::Graphics );
    cmdlist->copyTexture( stagingTexture, dstSlice, source, srcSlice );
    rowBytes = vhGetImageSliceSize( vhGetFormat( stagingDesc.format ), glm::ivec3( cmd->extent, 1 ) ).y;
    rowCount = stagingDesc.height;
    return true;
}

bool vhBackendReadback::RecordBuffer_DeviceStateLocked( nvrhi::IBuffer* source, uint64_t offset, uint64_t size )
{
    nvrhi::BufferDesc stagingDesc;
    stagingDesc.byteSize = size;
    stagingDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    stagingDesc.keepInitialState = true;
    stagingDesc.debugName = "VRHI Async Readback Staging Buffer";

    stagingBuffer = g_vhDevice->createBuffer( stagingDesc );
    if ( !stagingBuffer ) return false;
    query = g_vhDevice->createEventQuery();
    if ( !query ) return false;

    auto cmdlist = vhCmdListGet_DeviceStateLocked( nvrhi::CommandQueue::Graphics );
    cmdlist->copyBuffer( stagingBuffer, 0, source, offset, size );
    rowBytes = size;
    rowCount = 1;
    return true;
}

bool vhBackendReadback::Ready_DeviceStateLocked() const
{
    // A failed submission has no query and can be consumed or destroyed immediately.
    return !query || g_vhDevice->pollEventQuery( query );
}

void vhCmdBackendState::BE_DestroyReadback( vhReadbackID id )
{
    auto it = backendReadbacks.find( id );
    if ( it == backendReadbacks.end() ) return;

    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    if ( it->second->Ready_DeviceStateLocked() )
        backendReadbacks.erase( it );
    else
        it->second->abandoned = true;
}

void vhCmdBackendState::BE_ReapAbandonedReadbacks_DeviceStateLocked()
{
    for ( auto it = backendReadbacks.begin(); it != backendReadbacks.end(); )
    {
        const vhBackendReadback& entry = *it->second;
        if ( entry.abandoned && entry.Ready_DeviceStateLocked() )
            it = backendReadbacks.erase( it );
        else
            ++it;
    }
}

bool vhCmdBackendState::QueryReadback( vhReadbackID id, vhMem& outData )
{
    std::unique_ptr< vhBackendReadback > entry;
    {
        std::lock_guard< std::mutex > lock( backendMutex );
        auto it = backendReadbacks.find( id );
        if ( it == backendReadbacks.end() || it->second->abandoned ) return false;

        std::lock_guard< std::mutex > lockDevice( g_nvRHIStateMutex );
        if ( !it->second->Ready_DeviceStateLocked() ) return false;
        entry = std::move( it->second );
        backendReadbacks.erase( it );
    }

    entry->CopyTo( outData );
    return true;
}

void vhBackendReadback::CopyTo( vhMem& outData ) const
{
    if ( !stagingTexture && !stagingBuffer )
    {
        outData.clear();
        return;
    }

    const uint8_t* mapped = nullptr;
    size_t rowPitch = stagingTexture ? 0 : ( size_t ) rowBytes;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        if ( stagingTexture )
            mapped = ( const uint8_t* ) g_vhDevice->mapStagingTexture( stagingTexture, {}, nvrhi::CpuAccessMode::Read, &rowPitch );
        else
            mapped = ( const uint8_t* ) g_vhDevice->mapBuffer( stagingBuffer, nvrhi::CpuAccessMode::Read );
    }
    // Copy the packed rows outside both locks. A short pitch still needs an unmap.
    if ( !mapped || rowPitch < rowBytes )
    {
        VRHI_ERR( "vhGetReadback(): Cannot read the mapped staging data\n" );
        outData.clear();
        if ( !mapped ) return;
    }
    else
    {
        outData.resize( ( size_t ) ( rowBytes * rowCount ) );
        for ( uint32_t y = 0; y < rowCount; y++ )
        {
            memcpy( outData.data() + ( size_t ) y * rowBytes, mapped + ( size_t ) y * rowPitch, ( size_t ) rowBytes );
        }
    }

    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    if ( stagingTexture ) g_vhDevice->unmapStagingTexture( stagingTexture );
    else g_vhDevice->unmapBuffer( stagingBuffer );
}

// ------------ Slow Readback ------------

static void vhSubmitSlowReadback_DeviceStateLocked( nvrhi::ICommandList* cmdList, nvrhi::IEventQuery* fence )
{
    cmdList->close();
    if ( g_vhDevice->executeCommandList( cmdList, nvrhi::CommandQueue::Graphics ) != 0 )
        g_vhCmdQueueSubmitted[( uint64_t ) nvrhi::CommandQueue::Graphics] = true;
    g_vhDevice->setEventQuery( fence, nvrhi::CommandQueue::Graphics );
}

static void vhWaitForReadback( nvrhi::IEventQuery* fence )
{
    for ( int attempt = 0; attempt < 100000; attempt++ )
    {
        {
            std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
            if ( g_vhDevice->pollEventQuery( fence ) ) return;
        }
        std::this_thread::sleep_for( std::chrono::microseconds( 100 ) );
    }
}

void vhBackendTexture::ReadSlow( vhMem* outData, int mip, int layer ) const
{
    VRHI_PROFILE_FUNCTION();
    if ( info.samples > 1 )
    {
        VRHI_ERR( "vhReadTextureSlow() : Cannot read a multisampled texture!\n" );
        return;
    }
    if ( info.target == nvrhi::TextureDimension::Texture3D )
    {
        VRHI_ERR( "vhReadTextureSlow() : 3D textures are not supported for readback yet!\n" );
        return;
    }
    if ( !handle || !outData ) return;
    if ( mip < 0 || mip >= ( int ) mipInfo.size() )
    {
        VRHI_ERR( "vhReadTextureSlow: mip %d out of range (0..%d)\n", mip, ( int ) mipInfo.size() - 1 );
        return;
    }

    auto desc = handle->getDesc();
    desc.isVirtual = false;
    desc.isRenderTarget = false;
    desc.isUAV = false;
    desc.keepInitialState = true;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.debugName = "BE_ReadTextureSlow Staging Texture";
    desc.arraySize = 1;
    if ( desc.dimension == nvrhi::TextureDimension::Texture2DArray
        || desc.dimension == nvrhi::TextureDimension::TextureCube
        || desc.dimension == nvrhi::TextureDimension::TextureCubeArray )
    {
        desc.dimension = nvrhi::TextureDimension::Texture2D;
    }

    nvrhi::StagingTextureHandle stagingTex;
    {
        vhProfile( "BE_ReadTextureSlow_StagingCreate", true );
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        stagingTex = g_vhDevice->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
        vhProfile( "BE_ReadTextureSlow_StagingCreate", false );
    }
    if ( !stagingTex ) return;

    nvrhi::TextureSlice srcSlice;
    srcSlice.mipLevel = mip;
    srcSlice.arraySlice = layer;
    nvrhi::TextureSlice dstSlice;
    dstSlice.mipLevel = mip;

    vhProfile( "BE_ReadTextureSlow_Copy", true );
    nvrhi::EventQueryHandle fence;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        fence = g_vhDevice->createEventQuery();
        nvrhi::CommandListParameters params = { .queueType = nvrhi::CommandQueue::Graphics };
        auto cmdList = g_vhDevice->createCommandList( params );
        cmdList->open();
        cmdList->copyTexture( stagingTex, dstSlice, handle, srcSlice );
        vhSubmitSlowReadback_DeviceStateLocked( cmdList, fence );
    }
    vhWaitForReadback( fence );
    vhProfile( "BE_ReadTextureSlow_Copy", false );

    void* pData = nullptr;
    size_t rowPitch = 0;
    {
        vhProfile( "BE_ReadTextureSlow_Map", true );
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        pData = g_vhDevice->mapStagingTexture( stagingTex, dstSlice, nvrhi::CpuAccessMode::Read, &rowPitch );
        vhProfile( "BE_ReadTextureSlow_Map", false );
    }
    if ( !pData ) return;

    const auto& level = mipInfo[mip];
    if ( outData->size() < ( size_t ) level.slice_size ) outData->resize( level.slice_size );

    vhProfile( "BE_ReadTextureSlow_CopyCPU", true );
    for ( int y = 0; y < level.dimensions.y; ++y )
    {
        memcpy( outData->data() + ( size_t ) y * level.pitch, ( uint8_t* ) pData + ( size_t ) y * rowPitch, level.pitch );
    }
    vhProfile( "BE_ReadTextureSlow_CopyCPU", false );

    vhProfile( "BE_ReadTextureSlow_Unmap", true );
    std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
    g_vhDevice->unmapStagingTexture( stagingTex );
    vhProfile( "BE_ReadTextureSlow_Unmap", false );
}

void vhBackendBuffer::ReadSlow( vhMem* outData, uint64_t offset, uint64_t size ) const
{
    VRHI_PROFILE_FUNCTION();
    if ( !handle || !outData ) return;
    const uint64_t totalSize = desc.byteSize;
    if ( offset >= totalSize ) return;
    if ( size == 0 ) size = totalSize;
    size = std::min( size, totalSize - offset );

    nvrhi::BufferDesc stagingDesc;
    stagingDesc.byteSize = size;
    stagingDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    stagingDesc.keepInitialState = true;
    stagingDesc.debugName = "BE_ReadBufferSlow_Staging";

    nvrhi::BufferHandle staging;
    nvrhi::EventQueryHandle fence;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        staging = g_vhDevice->createBuffer( stagingDesc );
        if ( !staging ) return;
        fence = g_vhDevice->createEventQuery();
        nvrhi::CommandListParameters params = { .queueType = nvrhi::CommandQueue::Graphics };
        auto cmdList = g_vhDevice->createCommandList( params );
        cmdList->open();
        cmdList->copyBuffer( staging, 0, handle, offset, size );
        vhSubmitSlowReadback_DeviceStateLocked( cmdList, fence );
    }
    vhWaitForReadback( fence );

    outData->resize( size );
    void* pData = nullptr;
    {
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        pData = g_vhDevice->mapBuffer( staging, nvrhi::CpuAccessMode::Read );
    }
    if ( pData )
    {
        memcpy( outData->data(), pData, size );
        std::lock_guard< std::mutex > lock( g_nvRHIStateMutex );
        g_vhDevice->unmapBuffer( staging );
    }
}
