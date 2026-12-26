#include "Application.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <array>
#include <bit>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <Windows.h>

// ComPtr
#include <wrl/client.h>

//handle RAII
#include <wil/resource.h>

// d3d12 headers
#include <directx/d3d12.h>
#include <directx/d3dx12.h>

#include <DirectXMath.h>
#include <DirectXPackedVector.h>

// IDXGIFactory7
// IDXGIAdapter4
#include <dxgi1_6.h>

// IDXGIInfoQueue
// DXGIGetDebugInterface1
#include <dxgidebug.h>

//PixEvent
#include <pix3.h>

// stb image
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

// ImGUI
#include "imgui_impl_dx12.h"
#include "imgui.h"

extern "C" { __declspec(dllexport) extern const UINT D3D12SDKVersion = 621;}

extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\"; }

using Microsoft::WRL::ComPtr;
using namespace DirectX;
using namespace DirectX::PackedVector;

#pragma region Helper functions
static inline void ThrowIfFailed(HRESULT hr)
{
    if (FAILED(hr))
    {
        LPSTR buffer = nullptr;

        DWORD length = FormatMessageA(
            FORMAT_MESSAGE_ALLOCATE_BUFFER |
            FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr,
            static_cast<DWORD>(hr),
            0,
            reinterpret_cast<LPSTR>(&buffer),
            0,
            nullptr
        );

        std::string message;

        if (length != 0)
        {
            message.assign(buffer, length);
            LocalFree(buffer);

            // Remove trailing whitespace and newline characters.
            const auto pos = message.find_last_not_of(" \r\n\t");
            if (pos != std::string::npos)
                message.resize(pos + 1);
        }
        else
        {
            char hex[11];
            sprintf_s(hex, "0x%08lX",
                       static_cast<unsigned long>(hr));

            message = hex;
        }
        
#ifdef _DEBUG
        OutputDebugStringA(message.c_str());
        __debugbreak();
#endif
        
        throw std::runtime_error(message);
    }
} 

static inline HRESULT ReadFileToBlob(
    const std::filesystem::path& path,
    std::vector<BYTE>& blob)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    const std::streamsize size = file.tellg();
    if (size < 0)
        return E_FAIL;

    file.seekg(0, std::ios::beg);

    blob.resize(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(blob.data()), size))
    {
        return E_FAIL;
    }

    return S_OK;
}

static inline D3D12_SUBRESOURCE_DATA BufferSubResourceData( const void* data, SIZE_T dataSize )
{
    D3D12_SUBRESOURCE_DATA subresourceData = {};
    subresourceData.pData = data;
    subresourceData.RowPitch = dataSize;
    subresourceData.SlicePitch = subresourceData.RowPitch;
    return subresourceData;
}

#pragma endregion

// ImGui
struct ImGuiAppContext
{
    ComPtr<ID3D12DescriptorHeap> srvDescriptorHeap;
    UINT srcDescriptorSize = 0;

    static constexpr UINT MAX_IMGUI_DESCRIPTOR_COUNT = 64;
    std::array<UINT, MAX_IMGUI_DESCRIPTOR_COUNT> freeDescriptorIndices = {0};
    UINT numFreeDescriptors = MAX_IMGUI_DESCRIPTOR_COUNT;

    void init( IDXGISwapChain4* pSwapChain, ID3D12CommandQueue* pCommandQueue )
    {
        ComPtr<ID3D12Device> device;
        pSwapChain->GetDevice( IID_PPV_ARGS( &device ) );

        D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc = {};
        srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srvHeapDesc.NumDescriptors = MAX_IMGUI_DESCRIPTOR_COUNT;
        srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ThrowIfFailed( device->CreateDescriptorHeap( &srvHeapDesc, IID_PPV_ARGS( &srvDescriptorHeap ) ) );
        srvDescriptorHeap->SetName( L"ImGui SRV Descriptor Heap" );

        srcDescriptorSize = device->GetDescriptorHandleIncrementSize( D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV );

        for ( UINT i = 0; i < MAX_IMGUI_DESCRIPTOR_COUNT; ++i )
        {
            freeDescriptorIndices[ MAX_IMGUI_DESCRIPTOR_COUNT - 1 - i ] = i;
        }

        DXGI_SWAP_CHAIN_DESC1 swapChainDesc;
        pSwapChain->GetDesc1( &swapChainDesc );

        ImGui_ImplDX12_InitInfo init_info = {};
        init_info.Device = device.Get();
        init_info.RTVFormat = swapChainDesc.Format;
        init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        init_info.NumFramesInFlight = swapChainDesc.BufferCount;
        init_info.CommandQueue = pCommandQueue;
        init_info.UserData = this;

        init_info.SrvDescriptorHeap = srvDescriptorHeap.Get();
        init_info.SrvDescriptorAllocFn = []( ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_desc_handle, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu_desc_handle )
        {
            ImGuiAppContext* context = reinterpret_cast<ImGuiAppContext*>( info->UserData );
            if ( context->numFreeDescriptors == 0 )
            {
                throw std::runtime_error( "ImGui_ImplDX12_InitInfo: No free SRV descriptors available" );
            }

            UINT descIdx = context->freeDescriptorIndices[ --context->numFreeDescriptors ];

            CD3DX12_CPU_DESCRIPTOR_HANDLE cpuHandle( context->srvDescriptorHeap->GetCPUDescriptorHandleForHeapStart(), descIdx, context->srcDescriptorSize );
            *out_cpu_desc_handle = cpuHandle;

            CD3DX12_GPU_DESCRIPTOR_HANDLE gpuHandle( context->srvDescriptorHeap->GetGPUDescriptorHandleForHeapStart(), descIdx, context->srcDescriptorSize );
            *out_gpu_desc_handle = gpuHandle;

        };

        init_info.SrvDescriptorFreeFn = []( ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu_desc_handle, D3D12_GPU_DESCRIPTOR_HANDLE gpu_desc_handle )
        {
            ImGuiAppContext* context = reinterpret_cast<ImGuiAppContext*>( info->UserData );
            SIZE_T descIdx = ( cpu_desc_handle.ptr - context->srvDescriptorHeap->GetCPUDescriptorHandleForHeapStart().ptr ) / context->srcDescriptorSize;

            if ( ( descIdx >= MAX_IMGUI_DESCRIPTOR_COUNT )
                 || ( gpu_desc_handle.ptr - context->srvDescriptorHeap->GetGPUDescriptorHandleForHeapStart().ptr ) / context->srcDescriptorSize != descIdx )
            {
                throw std::runtime_error( "ImGui_ImplDX12_InitInfo: Invalid SRV descriptor index" );
            }
            context->freeDescriptorIndices[ context->numFreeDescriptors++ ] = static_cast<UINT>( descIdx );
        };

        ImGui_ImplDX12_Init( &init_info );
    }

    void shutdown()
    {
        ImGui_ImplDX12_Shutdown();
        srvDescriptorHeap.Reset();
        numFreeDescriptors = 0;
    }

};

#pragma region ApplicationImpl declaration
class Application::ApplicationImpl
{
public:
    ApplicationImpl();

    void initDX12(HWND);
    void cleanup();
    void update(float ElapsedTimeInSec, float DeltaTimeInSec);
    void render();
    void renderImGui();
    void resize();
    void handleEvent( const SDL_Event& event );

    void createDXGIFactory( HWND hwnd );
    void createDevice();
    void createCommandQueueObjects();
    void createComputeCommandQueueObjects();
    void createSwapChain( HWND hwnd );
    void createRTVHeap();
    void createRTVs();
    void createSyncObjects();
    void createCBVSRVUAVHeap();
    void createPipelineState();
    void createComputePipelineState();
    void uploadResourceData(ComPtr<ID3D12Resource> resource, D3D12_SUBRESOURCE_DATA* subResourceData, UINT firstSubresource = 0, UINT numSubresources = 1, D3D12_RESOURCE_STATES stateAfter = D3D12_RESOURCE_STATE_GENERIC_READ );
    void loadAssets();
    void initImGuiDx12();
    void createWinSizedResources(UINT width, UINT height);

    void recordCommandList();
    void recordComputeCommandList();
    void waitFrame2Finish();
    void beginFrame();
    void endFrame();

    CD3DX12_SHADER_BYTECODE createShaderBytecode(std::string_view shaderFileName, std::vector<BYTE>& shaderRaw);

    // number of back buffers
    static constexpr UINT BACKBUFFER_COUNT = 3;

    // DXGI factory and adapter
    ComPtr<IDXGIFactory7> dxgiFactory;
    ComPtr<IDXGIAdapter4> dxgiAdapter;

    // D3D12 device
    ComPtr<ID3D12Device> device;
    
    struct FrameContext
    {
        ComPtr<ID3D12Resource> renderTarget;
        ComPtr<ID3D12CommandAllocator> commandAllocator;
        UINT64 fenceValue = 0;
    } frameContexts[ BACKBUFFER_COUNT ];

    // Command queue, command allocator and command list
    ComPtr<ID3D12CommandQueue> commandQueue;
    ComPtr<ID3D12GraphicsCommandList> commandList;

    // Swap chain and rtv related resources
    ComPtr<IDXGISwapChain4> swapChain;
    ComPtr<ID3D12DescriptorHeap> rtvDescriptorHeap;
    UINT rtvDescriptorSize = 0;
    UINT frameIndex = 0;
    CD3DX12_VIEWPORT viewport;
    CD3DX12_RECT scissorRect;

    // pipeline state object
    ComPtr<ID3D12PipelineState> pipelineState;
    ComPtr<ID3D12RootSignature> rootSignature;

    ComPtr<ID3D12DescriptorHeap> cbvSrvUavDescriptorHeap;
    UINT cbvSrvUavDescriptorSize = 0;


    ComPtr<ID3D12Resource> texture;
    ComPtr<ID3D12Resource> LUT;

    // Compute shader
    ComPtr<ID3D12CommandQueue> csCommandQueue;
    ComPtr<ID3D12GraphicsCommandList> csCommandList;
    ComPtr<ID3D12CommandAllocator> csCommandAllocator;

    ComPtr<ID3D12PipelineState> csPipelineState;
    ComPtr<ID3D12RootSignature> csRootSignature;
    ComPtr<ID3D12Resource> CSParametersBufferSrv;

    // synchronization objects
    ComPtr<ID3D12Fence> fence;
    wil::unique_handle fenceEvent;
    UINT64 fenceToWaitFor = 0;

    ComPtr<ID3D12Fence> csFence;
    UINT64 csFenceToWaitFor = 0;

    static constexpr D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_12_0;


    ComPtr<IDXGIAdapter4> GetAdapter();

    ImGuiAppContext imguiContext;


    struct ViewParameters
    {
        unsigned int width;
        unsigned int height;
        XMFLOAT2 NDC2World_rows[ 3 ];
    };

    struct LissajousParameters
    {
        float a;
        float b;
        float ElapsedTimeInSec;
    };

    struct CSParametersBuffer
    {
        ViewParameters view;
        LissajousParameters lissajous;
    }* pCSParametersBufferData = nullptr;

    float zoom = 1.0f;


    

    std::filesystem::path runtime_path;
};

#pragma endregion

Application::ApplicationImpl::ApplicationImpl()
{
    std::wstring buffer(32768, L'\0');

    DWORD len = GetModuleFileNameW(
        nullptr,
        buffer.data(),
        static_cast<DWORD>(buffer.size())
    );

    if (len == 0 || len >= buffer.size())
        throw std::runtime_error("GetModuleFileNameW failed");

    buffer.resize(len);
    runtime_path = std::filesystem::path(buffer.c_str()).parent_path();
}

template<typename ResT>
inline static void GetWindowSize( HWND hwnd, ResT& width, ResT& height )
{
    RECT rc;
    GetClientRect( hwnd, &rc );
    width = static_cast<ResT>(rc.right - rc.left);
    height = static_cast<ResT>(rc.bottom - rc.top);
}

void Application::ApplicationImpl::createDXGIFactory( HWND hwnd )
{
    static UINT dxgiFactoryFlags = 0;
#ifdef _DEBUG
    ComPtr<ID3D12Debug1> debugController;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debugController.GetAddressOf()))))
    {
        debugController->EnableDebugLayer();
        debugController->SetEnableGPUBasedValidation( TRUE );
    }

    ComPtr<IDXGIInfoQueue> dxgiInfoQueue;
    if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(dxgiInfoQueue.GetAddressOf()))))
    {
        dxgiFactoryFlags = DXGI_CREATE_FACTORY_DEBUG;
        dxgiInfoQueue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR, true);
        dxgiInfoQueue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_CORRUPTION, true);

        DXGI_INFO_QUEUE_MESSAGE_ID hide[] =
        {
            80 /* IDXGISwapChain::GetContainingOutput: The swapchain's adapter does not control the output on which the swapchain's window resides. */,
        };
        DXGI_INFO_QUEUE_FILTER filter = {};
        filter.DenyList.NumIDs = static_cast<UINT>(std::size(hide));
        filter.DenyList.pIDList = hide;
        dxgiInfoQueue->AddStorageFilterEntries(DXGI_DEBUG_DXGI, &filter);
    }
#endif // _DEBUG

    ThrowIfFailed(CreateDXGIFactory2( dxgiFactoryFlags, IID_PPV_ARGS( &dxgiFactory ) ));
    ThrowIfFailed(dxgiFactory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER));
}

void Application::ApplicationImpl::createDevice()
{
    dxgiAdapter = GetAdapter(); // adapter for physical GPU
    ThrowIfFailed( D3D12CreateDevice( dxgiAdapter.Get(), featureLevel, IID_PPV_ARGS( &device ) ) );
    device->SetName( L"Direct3D 12 Device" );
}

void Application::ApplicationImpl::createCommandQueueObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};

    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

    ThrowIfFailed( device->CreateCommandQueue( &queueDesc, IID_PPV_ARGS( &commandQueue ) ) );
    commandQueue->SetName( L"Direct3D 12 Command Queue" );

    for ( UINT i = 0; i < BACKBUFFER_COUNT; ++i )
    {
        ThrowIfFailed( device->CreateCommandAllocator( D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS( &frameContexts[ i ].commandAllocator ) ) );
        frameContexts[ i ].commandAllocator->SetName( (L"Direct3D 12 Command Allocator " + std::to_wstring( i )).c_str() );
    }

    ThrowIfFailed( device->CreateCommandList( 0, D3D12_COMMAND_LIST_TYPE_DIRECT, frameContexts[ 0 ].commandAllocator.Get(), nullptr, IID_PPV_ARGS( &commandList ) ) );
    commandList->SetName( L"Direct3D 12 Command List" );
    ThrowIfFailed( commandList->Close() );
}

void Application::ApplicationImpl::createComputeCommandQueueObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};

    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;

    ThrowIfFailed( device->CreateCommandQueue( &queueDesc, IID_PPV_ARGS( &csCommandQueue ) ) );
    csCommandQueue->SetName( L"Direct3D 12 Compute Command Queue" );

    ThrowIfFailed( device->CreateCommandAllocator( D3D12_COMMAND_LIST_TYPE_DIRECT/*D3D12_COMMAND_LIST_TYPE_COMPUTE*/, IID_PPV_ARGS( &csCommandAllocator ) ) );
    csCommandAllocator->SetName( L"Direct3D 12 Compute Command Allocator" );

    ThrowIfFailed( device->CreateCommandList( 0, D3D12_COMMAND_LIST_TYPE_DIRECT/*D3D12_COMMAND_LIST_TYPE_COMPUTE*/, csCommandAllocator.Get(), nullptr, IID_PPV_ARGS( &csCommandList ) ) );
    csCommandList->SetName( L"Direct3D 12 Compute Command List" );
    ThrowIfFailed( csCommandList->Close() );

    ThrowIfFailed( device->CreateFence( 0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS( &csFence ) ) );
    csFence->SetName( L"Direct3D 12 Compute Fence" );

    csFenceToWaitFor = 0;
}


void Application::ApplicationImpl::createSwapChain( HWND hwnd )
{
    DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
    swapChainDesc.BufferCount = BACKBUFFER_COUNT;
    GetWindowSize( hwnd, swapChainDesc.Width, swapChainDesc.Height );
    swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swapChainDesc.SampleDesc.Count = 1;

    ComPtr<IDXGISwapChain1> swapChain1Tmp;

    ThrowIfFailed(dxgiFactory->CreateSwapChainForHwnd(
        commandQueue.Get(), 
        hwnd, 
        &swapChainDesc, 
        nullptr, 
        nullptr, 
        swapChain1Tmp.GetAddressOf()));

    swapChain1Tmp.As( &swapChain );

    frameIndex = swapChain->GetCurrentBackBufferIndex();

    viewport = CD3DX12_VIEWPORT( 0.0f, 0.0f, static_cast<float>( swapChainDesc.Width ), static_cast<float>( swapChainDesc.Height ) );
    scissorRect = CD3DX12_RECT( 0, 0, static_cast<LONG>( swapChainDesc.Width ), static_cast<LONG>( swapChainDesc.Height ) );
}

void Application::ApplicationImpl::createRTVHeap()
{
    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.NumDescriptors = BACKBUFFER_COUNT;
    rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

    ThrowIfFailed(device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvDescriptorHeap)));
    rtvDescriptorHeap->SetName( L"RTV Descriptor Heap" );
    rtvDescriptorSize = device->GetDescriptorHandleIncrementSize( D3D12_DESCRIPTOR_HEAP_TYPE_RTV );
}

void Application::ApplicationImpl::createRTVs()
{
    CD3DX12_CPU_DESCRIPTOR_HANDLE rtvHandle( rtvDescriptorHeap->GetCPUDescriptorHandleForHeapStart() );
    for ( UINT i = 0; i < BACKBUFFER_COUNT; ++i )
    {
        ThrowIfFailed( swapChain->GetBuffer( i, IID_PPV_ARGS( &frameContexts[ i ].renderTarget )));
        device->CreateRenderTargetView( frameContexts[ i ].renderTarget.Get(), nullptr, rtvHandle);
        rtvHandle.Offset( 1, rtvDescriptorSize );
    }

}

void Application::ApplicationImpl::createSyncObjects()
{
    ThrowIfFailed( device->CreateFence( frameContexts[ frameIndex ].fenceValue, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    fence->SetName( L"Direct3D 12 Fence" );

    fenceEvent = wil::unique_handle( CreateEvent( nullptr, FALSE, FALSE, nullptr ) );
    if ( !fenceEvent )
    {
        ThrowIfFailed( HRESULT_FROM_WIN32( GetLastError() ) );
    }
}

void Application::ApplicationImpl::createCBVSRVUAVHeap()
{
    D3D12_DESCRIPTOR_HEAP_DESC cbvSrvUavHeapDesc = {};
    cbvSrvUavHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    cbvSrvUavHeapDesc.NumDescriptors = 4;
    cbvSrvUavHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

    ThrowIfFailed(device->CreateDescriptorHeap(&cbvSrvUavHeapDesc, IID_PPV_ARGS(&cbvSrvUavDescriptorHeap)));
    cbvSrvUavDescriptorHeap->SetName( L"CBV, SRV and UAV Descriptor Heap" );
    cbvSrvUavDescriptorSize = device->GetDescriptorHandleIncrementSize( D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV );
}


void Application::ApplicationImpl::createPipelineState()
{
    // root signature

    CD3DX12_STATIC_SAMPLER_DESC samplerDesc( 0, D3D12_FILTER_MIN_MAG_MIP_LINEAR );

    CD3DX12_DESCRIPTOR_RANGE1 ranges[ 1 ];

    ranges[0].Init( D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE, 2 );

    CD3DX12_ROOT_PARAMETER1 rootParameters[ 1 ];

    rootParameters[ 0 ].InitAsDescriptorTable( 1, &ranges[ 0 ], D3D12_SHADER_VISIBILITY_PIXEL );

    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC  versionedRootSignatureDesc;
    versionedRootSignatureDesc.Init_1_1(1, rootParameters, 1, &samplerDesc, 
                                     D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT // The app is opting in to using the Input Assembler 
                                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
                                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_AMPLIFICATION_SHADER_ROOT_ACCESS    
                                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS
                                   | D3D12_ROOT_SIGNATURE_FLAG_DENY_MESH_SHADER_ROOT_ACCESS
                                   

    );

    ComPtr<ID3DBlob> signature;
    ComPtr<ID3DBlob> error;
    ThrowIfFailed(D3D12SerializeVersionedRootSignature(&versionedRootSignatureDesc, &signature, &error));
    ThrowIfFailed(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&rootSignature)));

    
    std::vector<BYTE> shaderBlobVS;
    std::vector<BYTE> shaderBlobPS;

    DXGI_SWAP_CHAIN_DESC1 swapChainDesc;
    swapChain->GetDesc1( &swapChainDesc );

    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.pRootSignature = rootSignature.Get();
    psoDesc.VS = createShaderBytecode( "compute_texture_vertex.dxil", shaderBlobVS );
    psoDesc.PS = createShaderBytecode( "compute_texture_pixel.dxil", shaderBlobPS );
    psoDesc.BlendState = CD3DX12_BLEND_DESC( D3D12_DEFAULT );
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.RasterizerState = CD3DX12_RASTERIZER_DESC( D3D12_DEFAULT );
    psoDesc.DepthStencilState.DepthEnable = FALSE;
    psoDesc.DepthStencilState.StencilEnable = FALSE;
    psoDesc.InputLayout = { nullptr, 0 };
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[ 0 ] = swapChainDesc.Format;
    psoDesc.SampleDesc = swapChainDesc.SampleDesc;
    psoDesc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

    ThrowIfFailed( device->CreateGraphicsPipelineState( &psoDesc, IID_PPV_ARGS( &pipelineState ) ) );

}

void Application::ApplicationImpl::createComputePipelineState()
{
    // Compute shader pipeline state

    CD3DX12_ROOT_PARAMETER1 csRootParameters[ 2 ] = {};
    CD3DX12_DESCRIPTOR_RANGE1 csRange;
    csRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0);
    csRootParameters[ 0 ].InitAsDescriptorTable(1, &csRange);
    csRootParameters[ 1 ].InitAsShaderResourceView( 0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_ALL );

    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC  csVersionedRootSignatureDesc;
    csVersionedRootSignatureDesc.Init_1_1( 2, csRootParameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE );

    ComPtr<ID3DBlob> csSignature;
    ComPtr<ID3DBlob> csError;
    ThrowIfFailed(D3D12SerializeVersionedRootSignature(&csVersionedRootSignatureDesc, &csSignature, &csError));
    ThrowIfFailed(device->CreateRootSignature(0, csSignature->GetBufferPointer(), csSignature->GetBufferSize(), IID_PPV_ARGS(&csRootSignature)));

    std::vector<BYTE> shaderBlobCS;
    
    D3D12_COMPUTE_PIPELINE_STATE_DESC csPsoDesc = {};
    csPsoDesc.pRootSignature = csRootSignature.Get();
    csPsoDesc.CS = createShaderBytecode( "compute_compute.dxil", shaderBlobCS );

    ThrowIfFailed( device->CreateComputePipelineState( &csPsoDesc, IID_PPV_ARGS( &csPipelineState ) ) );
}

void Application::ApplicationImpl::uploadResourceData(ComPtr<ID3D12Resource> resource, D3D12_SUBRESOURCE_DATA* subResourceData, UINT firstSubresource, UINT numSubresources, D3D12_RESOURCE_STATES stateAfter)
{
    ComPtr<ID3D12Resource> uploadBuffer;
    CD3DX12_HEAP_PROPERTIES heapProps( D3D12_HEAP_TYPE_UPLOAD );

    UINT64 resourceDescSize = GetRequiredIntermediateSize( resource.Get(), firstSubresource, numSubresources);

    D3D12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer( resourceDescSize );

    ThrowIfFailed( device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &bufferDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS( &uploadBuffer ) ) );

    ComPtr<ID3D12CommandAllocator> uploadCommandAllocator;
    ThrowIfFailed( device->CreateCommandAllocator( D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&uploadCommandAllocator) ) );
    ComPtr<ID3D12GraphicsCommandList> uploadCommandList;
    ThrowIfFailed( device->CreateCommandList( 0, D3D12_COMMAND_LIST_TYPE_DIRECT,  uploadCommandAllocator.Get(), nullptr, IID_PPV_ARGS(&uploadCommandList)));
    ThrowIfFailed( uploadCommandList->Close() );

    ThrowIfFailed( uploadCommandAllocator->Reset());
    ThrowIfFailed( uploadCommandList->Reset( uploadCommandAllocator.Get(), nullptr ) );
    {
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition( resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST );
        uploadCommandList->ResourceBarrier( 1, &barrier );
    }

    ComPtr<ID3D12Fence> uploadFence;
    ThrowIfFailed( device->CreateFence( 0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS( &uploadFence ) ) );
    wil::unique_handle uploadFenceEvent( CreateEvent( nullptr, FALSE, FALSE, "Upload Event" ) );



    UpdateSubresources( uploadCommandList.Get(), resource.Get(), uploadBuffer.Get(), 0, firstSubresource, numSubresources, subResourceData );
    
    {
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition( resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, stateAfter );
        uploadCommandList->ResourceBarrier( 1, &barrier );
    }

    ThrowIfFailed( uploadCommandList->Close() );

    commandQueue->ExecuteCommandLists( 1, CommandListCast( uploadCommandList.GetAddressOf() ) );

    commandQueue->Signal( uploadFence.Get(), 1 );

    ThrowIfFailed( uploadFence->SetEventOnCompletion( 1, uploadFenceEvent.get() ) );
    
    WaitForSingleObject( uploadFenceEvent.get(), INFINITE );

    uploadBuffer.Reset();
}

void Application::ApplicationImpl::loadAssets()
{
    {
        CD3DX12_HEAP_PROPERTIES heapProps( D3D12_HEAP_TYPE_UPLOAD );
        CD3DX12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer( sizeof( CSParametersBuffer ) );

        ThrowIfFailed( device->CreateCommittedResource(
            &heapProps,
            D3D12_HEAP_FLAG_NONE,
            &bufferDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            IID_PPV_ARGS( &CSParametersBufferSrv ) ) );

        CSParametersBufferSrv->SetName( L"CS Structured Buffer SRV" );

        /*D3D12_CONSTANT_BUFFER_VIEW_DESC cbvDesc = {};
        cbvDesc.BufferLocation = CSParametersBufferSrv->GetGPUVirtualAddress();
        cbvDesc.SizeInBytes = sizeof( CSParametersBuffer );

        device->CreateConstantBufferView( &cbvDesc, cbvSrvUavDescriptorHeap->GetCPUDescriptorHandleForHeapStart() );*/

        CD3DX12_RANGE readRange( 0, 0 );
        ThrowIfFailed( CSParametersBufferSrv->Map( 0, &readRange, reinterpret_cast<void**>( &pCSParametersBufferData ) ) );
    }
    
    {
        CD3DX12_HEAP_PROPERTIES heapProps( D3D12_HEAP_TYPE_DEFAULT );
        CD3DX12_RESOURCE_DESC textureDesc = CD3DX12_RESOURCE_DESC::Tex1D( DXGI_FORMAT_R8G8B8A8_UNORM, 3 );

        ThrowIfFailed( device->CreateCommittedResource(
            &heapProps,
            D3D12_HEAP_FLAG_NONE,
            &textureDesc,
            D3D12_RESOURCE_STATE_COMMON,
            nullptr,
            IID_PPV_ARGS( &LUT ) ) );

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};

        srvDesc.Format = textureDesc.Format;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture1D.MostDetailedMip = 0;
        srvDesc.Texture1D.MipLevels = 1;
        srvDesc.Texture1D.ResourceMinLODClamp = 0.0f;
        
        std::vector<XMUBYTE4> lutData={ XMUBYTE4( uint8_t(0u), 0u, 0u, 255u ), XMUBYTE4( uint8_t(153), 26, 0, 255 ), XMUBYTE4( uint8_t(255), 255,127, 255 ) };
        D3D12_SUBRESOURCE_DATA subResourceData = {};
        subResourceData.pData = lutData.data();
        subResourceData.RowPitch = lutData.size() * sizeof( XMUBYTE4 );
        subResourceData.SlicePitch = subResourceData.RowPitch;

        uploadResourceData( LUT, &subResourceData, 0, 1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE );

        device->CreateShaderResourceView( LUT.Get(), &srvDesc, 
                                          CD3DX12_CPU_DESCRIPTOR_HANDLE( cbvSrvUavDescriptorHeap->GetCPUDescriptorHandleForHeapStart() ).Offset( 3, cbvSrvUavDescriptorSize ) );


    }

    {
        UINT width, height;
        HWND hwnd = NULL;
        swapChain->GetHwnd( &hwnd );
        GetWindowSize( hwnd, width, height );

        createWinSizedResources( width, height );
    }
    

}

void Application::ApplicationImpl::initImGuiDx12()
{
    imguiContext.init( swapChain.Get(), commandQueue.Get() );
}

void Application::ApplicationImpl::createWinSizedResources( UINT width, UINT height )
{
    CD3DX12_RESOURCE_DESC textureDesc = CD3DX12_RESOURCE_DESC::Tex2D( DXGI_FORMAT_R32_FLOAT, width, height, 1, 1 );
    textureDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    CD3DX12_HEAP_PROPERTIES texHeapProps( D3D12_HEAP_TYPE_DEFAULT );

    ThrowIfFailed( device->CreateCommittedResource(
        &texHeapProps,
        D3D12_HEAP_FLAG_NONE,
        &textureDesc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        nullptr,
        IID_PPV_ARGS( &texture ) ) );

    texture->SetName( L"Texture" );

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};

    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MostDetailedMip = 0;
    srvDesc.Texture2D.PlaneSlice = 0;
    srvDesc.Texture2D.ResourceMinLODClamp = 0.0f;

    device->CreateShaderResourceView( texture.Get(), &srvDesc, 
                                      CD3DX12_CPU_DESCRIPTOR_HANDLE( cbvSrvUavDescriptorHeap->GetCPUDescriptorHandleForHeapStart() ).Offset( 2, cbvSrvUavDescriptorSize ) );

    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
    uavDesc.Format = DXGI_FORMAT_R32_FLOAT;
    uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uavDesc.Texture2D.MipSlice = 0;
    uavDesc.Texture2D.PlaneSlice = 0;

    device->CreateUnorderedAccessView( texture.Get(), nullptr, &uavDesc,
                                       CD3DX12_CPU_DESCRIPTOR_HANDLE( cbvSrvUavDescriptorHeap->GetCPUDescriptorHandleForHeapStart() ).Offset( 0, cbvSrvUavDescriptorSize ) );
}

void Application::ApplicationImpl::initDX12(HWND hwnd)
{
    createDXGIFactory(hwnd);

    createDevice();
    createCommandQueueObjects();
    createComputeCommandQueueObjects();
    createSwapChain(hwnd);
    createRTVHeap();
    createRTVs();
    createSyncObjects();
    createCBVSRVUAVHeap();
    loadAssets();
    createPipelineState();
    createComputePipelineState();
    initImGuiDx12();
}

ComPtr<IDXGIAdapter4> Application::ApplicationImpl::GetAdapter()
{
    ComPtr<IDXGIAdapter4> adapter;
    for (UINT adapterIndex = 0; ; ++adapterIndex)
    {
        if (dxgiFactory->EnumAdapterByGpuPreference(adapterIndex, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) == DXGI_ERROR_NOT_FOUND)
        {
            break; // No more adapters to enumerate.
        }
        DXGI_ADAPTER_DESC3 desc;
        adapter->GetDesc3(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE)
        {
            // Don't select the Basic Render Driver adapter.
            continue;
        }
        // Check to see if the adapter supports Direct3D 12, but don't create the actual device yet.
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), featureLevel, _uuidof(ID3D12Device), nullptr)))
        {
            break;
        }
    }
    return adapter;
}

void Application::ApplicationImpl::cleanup()
{
    waitFrame2Finish();
    imguiContext.shutdown();
}

void Application::ApplicationImpl::waitFrame2Finish()
{
    PIXScopedEvent( commandQueue.Get(), PIX_COLOR(255, 0, 0), L"Wait for frame to finish");

    frameContexts[ frameIndex ].fenceValue = ++fenceToWaitFor;
    ThrowIfFailed( commandQueue->Signal( fence.Get(), frameContexts[ frameIndex ].fenceValue ) );
    if ( fence->GetCompletedValue() < frameContexts[ frameIndex ].fenceValue )
    {
        ThrowIfFailed( fence->SetEventOnCompletion( fenceToWaitFor, fenceEvent.get() ) );
        WaitForSingleObject( fenceEvent.get(), INFINITE );
    }

}

void Application::ApplicationImpl::beginFrame()
{
    PIXScopedEvent( commandQueue.Get(), PIX_COLOR(255, 255, 0), L"beginFrame");

    if ( fence->GetCompletedValue() < frameContexts[ frameIndex ].fenceValue )
    {
        ThrowIfFailed( fence->SetEventOnCompletion( frameContexts[ frameIndex ].fenceValue, fenceEvent.get() ) );
        WaitForSingleObject( fenceEvent.get(), INFINITE );
    }
}

void Application::ApplicationImpl::endFrame()
{
    HRESULT hr = swapChain->Present( 1, 0 );

    if (FAILED(hr) )
    {
        HRESULT reason = S_OK;
        if ( DXGI_ERROR_DEVICE_REMOVED ==  hr || DXGI_ERROR_DEVICE_RESET == hr )
        {
            // The device has been removed.
            // You should recreate the device and all its resources.
            reason = device->GetDeviceRemovedReason();
            ThrowIfFailed(reason);
        }
        else
        {
            ThrowIfFailed( hr );
        }
    }

    PIXScopedEvent( commandQueue.Get(), PIX_COLOR(0, 255, 0), L"endFrame");

    frameContexts[ frameIndex ].fenceValue = ++fenceToWaitFor;
    ThrowIfFailed( commandQueue->Signal( fence.Get(), frameContexts[ frameIndex ].fenceValue ) );
    frameIndex = swapChain->GetCurrentBackBufferIndex();
}

CD3DX12_SHADER_BYTECODE Application::ApplicationImpl::createShaderBytecode( std::string_view shaderFileName, std::vector<BYTE>& shaderRaw )
{
    ThrowIfFailed(ReadFileToBlob(runtime_path / "shaders" / shaderFileName, shaderRaw));
    
    return CD3DX12_SHADER_BYTECODE(shaderRaw.data(), shaderRaw.size());
}

void Application::ApplicationImpl::update(float ElapsedTimeInSec, float DeltaTimeInSec)
{

    pCSParametersBufferData->view.width = static_cast<unsigned int>( viewport.Width );
    pCSParametersBufferData->view.height = static_cast<unsigned int>( viewport.Height );

    float aspectRatio = viewport.Width / viewport.Height;

    XMFLOAT2 aspectRatioScale = ( ( aspectRatio >= 1.0f ) ? XMFLOAT2( aspectRatio, 1.0f ) : XMFLOAT2( 1.0f, 1.0f / aspectRatio ) );

    XMFLOAT2 worldViewport[ 2 ] = { XMFLOAT2( -aspectRatioScale.x / zoom, -aspectRatioScale.y / zoom ), XMFLOAT2( aspectRatioScale.x / zoom, aspectRatioScale.y / zoom ) };

    pCSParametersBufferData->view.NDC2World_rows[ 0 ] = XMFLOAT2( (worldViewport[ 1 ].x - worldViewport[ 0 ].x) / float(viewport.Width), 0.0f );
    pCSParametersBufferData->view.NDC2World_rows[ 1 ] = XMFLOAT2( 0.0f, ( worldViewport[ 0 ].y - worldViewport[ 1 ].y ) / float( viewport.Height ) );
    pCSParametersBufferData->view.NDC2World_rows[ 2 ] = XMFLOAT2( worldViewport[ 0 ].x, worldViewport[ 1 ].y );
    pCSParametersBufferData->lissajous.a = 3.0f;
    pCSParametersBufferData->lissajous.b = 2.0f;
    pCSParametersBufferData->lissajous.ElapsedTimeInSec = ElapsedTimeInSec;
}

void Application::ApplicationImpl::recordCommandList()
{
    // Reset command allocator and command list
    //ThrowIfFailed( frameContexts[ frameIndex ].commandAllocator->Reset());
    //ThrowIfFailed( commandList->Reset( frameContexts[ frameIndex ].commandAllocator.Get(), pipelineState.Get()));

    PIXBeginEvent( commandList.Get(), PIX_COLOR( 255, 255, 0 ), L"Record command list" );
    

    auto textureUAV2PS = CD3DX12_RESOURCE_BARRIER::Transition(
        texture.Get(),
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
    );

    commandList->ResourceBarrier(1, &textureUAV2PS);

    commandList->SetDescriptorHeaps( 1, cbvSrvUavDescriptorHeap.GetAddressOf() );
    commandList->SetPipelineState( pipelineState.Get() );
    commandList->SetGraphicsRootSignature( rootSignature.Get() );
    CD3DX12_GPU_DESCRIPTOR_HANDLE cbvSrvUavDescriptorHandle( cbvSrvUavDescriptorHeap->GetGPUDescriptorHandleForHeapStart() );
    commandList->SetGraphicsRootDescriptorTable( 0, cbvSrvUavDescriptorHandle );

    commandList->RSSetViewports( 1, &viewport );
    commandList->RSSetScissorRects( 1, &scissorRect );

    CD3DX12_RESOURCE_BARRIER rtTransitionBarrier = CD3DX12_RESOURCE_BARRIER::Transition(
        frameContexts[ frameIndex ].renderTarget.Get(),
        D3D12_RESOURCE_STATE_PRESENT,
        D3D12_RESOURCE_STATE_RENDER_TARGET
    );

    commandList->ResourceBarrier( 1, &rtTransitionBarrier );

    CD3DX12_CPU_DESCRIPTOR_HANDLE rtvHandle( rtvDescriptorHeap->GetCPUDescriptorHandleForHeapStart(), frameIndex, rtvDescriptorSize );
    const float clearColor[] = { 0.0f, 0.25f, 0.5f, 1.0f };

    commandList->OMSetRenderTargets( 1, &rtvHandle, FALSE, nullptr );
    commandList->ClearRenderTargetView( rtvHandle, clearColor, 0, nullptr );

    commandList->IASetPrimitiveTopology( D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST );
    commandList->DrawInstanced( 3, 1, 0, 0 );
    auto texturePS2UAV = CD3DX12_RESOURCE_BARRIER::Transition(
        texture.Get(),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS
    );

    commandList->ResourceBarrier(1, &texturePS2UAV);

    renderImGui();

    rtTransitionBarrier = CD3DX12_RESOURCE_BARRIER::Transition(
        frameContexts[ frameIndex ].renderTarget.Get(),
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_PRESENT
    );

    commandList->ResourceBarrier( 1, &rtTransitionBarrier );
    PIXEndEvent( commandList.Get() );
    ThrowIfFailed( commandList->Close() );
}

void Application::ApplicationImpl::recordComputeCommandList()
{
    ThrowIfFailed( frameContexts[ frameIndex ].commandAllocator->Reset() );
    ThrowIfFailed( commandList->Reset( frameContexts[ frameIndex ].commandAllocator.Get(), csPipelineState.Get() ) );
    
    PIXBeginEvent( commandList.Get(), PIX_COLOR( 0, 0, 255 ), L"Compute" );

    commandList->SetDescriptorHeaps( 1, cbvSrvUavDescriptorHeap.GetAddressOf() );

    commandList->SetPipelineState( csPipelineState.Get() );
    commandList->SetComputeRootSignature( csRootSignature.Get() );
    commandList->SetComputeRootDescriptorTable( 0, CD3DX12_GPU_DESCRIPTOR_HANDLE( cbvSrvUavDescriptorHeap->GetGPUDescriptorHandleForHeapStart() ) );
    commandList->SetComputeRootShaderResourceView( 1, CSParametersBufferSrv->GetGPUVirtualAddress() );

    commandList->Dispatch( ( viewport.Width + 7 ) / 8, ( viewport.Height + 7 ) / 8, 1 );
    PIXEndEvent( commandList.Get() );
    //ThrowIfFailed( commandList->Close() );
}

void Application::ApplicationImpl::render()
{
    PIXScopedEvent( commandQueue.Get(), PIX_COLOR( 0, 0, 255 ), L"Render" );
    beginFrame();

    recordComputeCommandList();
    /*csCommandQueue->ExecuteCommandLists( 1, CommandListCast( csCommandList.GetAddressOf() ) );
    csCommandQueue->Signal( csFence.Get(), ++csFenceToWaitFor );

    commandQueue->Wait( csFence.Get(), csFenceToWaitFor );*/


    //commandQueue->ExecuteCommandLists( 1, CommandListCast( csCommandList.GetAddressOf() ) );

    recordCommandList();

    commandQueue->ExecuteCommandLists( 1, CommandListCast( commandList.GetAddressOf() ) );

    endFrame();
}

void Application::ApplicationImpl::renderImGui()
{
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();

    ImGui::ShowDemoWindow();

    ImGui::Render();

    commandList->SetDescriptorHeaps( 1, imguiContext.srvDescriptorHeap.GetAddressOf() );
    ImGui_ImplDX12_RenderDrawData( ImGui::GetDrawData(), commandList.Get() );
}

void Application::ApplicationImpl::resize()
{
    HWND hwnd=nullptr;
    swapChain->GetHwnd( &hwnd );
    UINT width = 0;
    UINT height = 0;
    GetWindowSize( hwnd, width, height );

    waitFrame2Finish();

    //DXGI_SWAP_CHAIN_DESC1 swapChainDesc;
    //swapChain->GetDesc1( &swapChainDesc );

    for ( UINT i = 0; i < BACKBUFFER_COUNT; ++i )
    {
        frameContexts[ i ].renderTarget.Reset();
        frameContexts[ i ].fenceValue = frameContexts[ frameIndex ].fenceValue;
    }

    swapChain->ResizeBuffers(
        BACKBUFFER_COUNT,
        width,
        height,
        DXGI_FORMAT_UNKNOWN,
        0
    );

    frameIndex = swapChain->GetCurrentBackBufferIndex();

    createRTVs();

    createWinSizedResources( width, height );

    viewport = CD3DX12_VIEWPORT( 0.0f, 0.0f, static_cast<float>( width ), static_cast<float>( height ) );
    scissorRect = CD3DX12_RECT( 0, 0, static_cast<LONG>( width ), static_cast<LONG>( height ) );

    waitFrame2Finish();
}

void Application::ApplicationImpl::handleEvent( const SDL_Event& event )
{
    switch ( event.type )
    {
    case SDL_EVENT_MOUSE_WHEEL:
        zoom *= powf( 0.9f, static_cast<float>( event.wheel.y ) );
        break;
    default:
        break;
    }
}

Application::Application()
    : pimpl( std::make_unique<ApplicationImpl>() )
{}

Application::~Application() = default;

void Application::initDX12(void* _hwnd)
{
    pimpl.get()->initDX12(static_cast<HWND>(_hwnd));
}

void Application::cleanup()
{
    pimpl.get()->cleanup();
}

void Application::update(float ElapsedTimeInSec, float DeltaTimeInSec)
{
    pimpl.get()->update(ElapsedTimeInSec, DeltaTimeInSec);
}

void Application::render()
{
    pimpl.get()->render();
}

void Application::resize()
{
    pimpl.get()->resize();
}

void Application::handleEvent( const SDL_Event& event )
{
    pimpl.get()->handleEvent( event );
}