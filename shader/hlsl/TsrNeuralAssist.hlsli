#ifndef TSR_NEURAL_ASSIST_INCLUDED
#define TSR_NEURAL_ASSIST_INCLUDED

// The two heads estimate history confidence and the benefit of using the spatially
// reconstructed edge sample. Fine-tuned on engine captures (live-base) against 64-spp native references.
// Regenerate with tools/tsr_neural_finetune.py.
float2 PredictTsrBlend(float4 features, float motion)
{
    float3 hidden = max(0, float3(
        dot(features, float4(-.644781, .570579, .432518, .151635)) - .140703 * motion + .256640,
        dot(features, float4(.617544, -.277750, .709368, .536190)) - .345512 * motion - .103156,
        dot(features, float4(.286163, .219263, 1.091214, -.144512)) - .110416 * motion - .457049));
    return saturate(float2(
        dot(hidden, float3(.096834, .841990, -1.103034)) + .008930,
        dot(hidden, float3(-.518272, .191265, .127236)) + .633209));
}

#endif
