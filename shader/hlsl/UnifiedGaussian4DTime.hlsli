#ifndef UNIFIED_GAUSSIAN_4D_TIME
#define UNIFIED_GAUSSIAN_4D_TIME

// Gaussian temporal marginal with compact C1 support; z is a signed number of sigmas.
float Gaussian4DTemporalWeight(float z)
{
    z = abs(z);
    if (z >= 4.0) return 0.0;
    float q = saturate(4.0 - z);
    return exp(-0.5 * z * z) * (q * q * (3.0 - 2.0 * q));
}
#endif
