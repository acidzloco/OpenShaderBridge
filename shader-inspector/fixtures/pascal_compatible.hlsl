// Pascal-compatible HLSL shader - should PASS with zero issues
// Targets Feature Level 12_1 (GTX 1080 Ti)

#include "dx12_helpers.hlsli"

// Constant buffer with strict 16-byte alignment
cbuffer PerFrameCB : register(b0) {
    float4x4 ViewProjection;        // 64 bytes
    float4   CameraPosition;        // 16 bytes
    float4   LightDirection;        // 16 bytes
    float4   LightColor;            // 16 bytes
    float    Time;                  // 4 bytes
    float3   Padding;               // 12 bytes = 128 bytes total (8 * 16)
};

// Vertex shader input
struct VSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float2 TexCoord : TEXCOORD0;
};

// Vertex shader output
struct VSOutput {
    float4 Position : SV_Position;
    float3 WorldPos : TEXCOORD0;
    float3 Normal   : TEXCOORD1;
    float2 TexCoord : TEXCOORD2;
};

// Vertex shader - standard pipeline, no wave/mesh/DXR
VSOutput VSMain(VSInput input) {
    VSOutput output;
    float4 worldPos = mul(float4(input.Position, 1.0), WorldMatrix);
    output.Position = mul(worldPos, ViewProjection);
    output.WorldPos = worldPos.xyz;
    output.Normal   = normalize(mul(input.Normal, (float3x3)WorldMatrix));
    output.TexCoord = input.TexCoord;
    return output;
}

// Pixel shader - standard lighting
Texture2D AlbedoMap : register(t0);
SamplerState LinearSampler : register(s0);

float4 PSMain(VSOutput input) : SV_Target {
    float3 albedo = AlbedoMap.Sample(LinearSampler, input.TexCoord).rgb;
    float3 normal = normalize(input.Normal);
    float3 lightDir = normalize(-LightDirection.xyz);

    float NdotL = max(dot(normal, lightDir), 0.0);
    float3 diffuse = albedo * LightColor.rgb * NdotL;

    // Specular (Blinn-Phong)
    float3 viewDir = normalize(CameraPosition.xyz - input.WorldPos);
    float3 halfDir = normalize(lightDir + viewDir);
    float spec = pow(max(dot(normal, halfDir), 0.0), 32.0);
    float3 specular = LightColor.rgb * spec * 0.5;

    return float4(diffuse + specular, 1.0);
}

// Compute shader - standard, no wave intrinsics
RWStructuredBuffer<float4> OutputBuffer : register(u0);

[numthreads(16, 16, 1)]
void CSMain(uint3 dispatchThreadID : SV_DispatchThreadID) {
    uint idx = dispatchThreadID.y * 1024 + dispatchThreadID.x;
    float2 uv = float2(dispatchThreadID.xy) / 1024.0;

    // Simple compute work - no wave ops
    float val = sin(uv.x * 3.14159 * 8.0) * cos(uv.y * 3.14159 * 8.0);
    OutputBuffer[idx] = float4(val, val, val, 1.0);
}

// Geometry shader - optional, for amplification-like work
[maxvertexcount(4)]
void GSMain(triangle VSOutput input[3], inout TriangleStream<VSOutput> stream) {
    for (int i = 0; i < 3; i++) {
        stream.Append(input[i]);
    }
    // Could add sprite expansion here for particle systems
}