#ifndef UNIFIED_FIELD_ANALYTIC_SPHERE_HLSLI
#define UNIFIED_FIELD_ANALYTIC_SPHERE_HLSLI

#include "UnifiedFieldGBuffer.hlsli"

static const uint UnifiedFieldSphereHit = 0u;
static const uint UnifiedFieldSphereMiss = 1u;
static const uint UnifiedFieldSphereInvalid = 2u;
static const uint UnifiedFieldSphereUnresolved = 3u;
static const uint UnifiedFieldSphereUnsupported = 4u;

struct UnifiedFieldSphereQuery
{
    float4 originMin;     // xyz world-space ray origin in a small local frame, w start.
    float4 directionMax;  // xyz displacement per parameter, w end.
    float4 tolerance;     // x maximum total first-root bracket width in ray parameter units.
    uint4 program;        // x first buffer node, y count (must be exactly one Sphere).
};

struct UnifiedFieldSphereResult
{
    float4 normalT;       // xyz world-space approximate surface normal, w representative parameter.
    float lower, upper;   // Certified first-root bracket. The representative is NOT an exact root.
    uint material;
    uint status;
};

// Only the sign proof uses these outward intervals. They enclose the exact
// expression on representable inputs assuming binary32 add/sub/mul at most
// one adjacent float from the exact result, without reassociation/fusion.
// Normal finite input ranges are enforced below. Near flushed/subnormal
// arithmetic results the envelope expands to +/- FLT_MIN, so unsupported
// denormals never establish a sign. sqrt/div are PROPOSAL ONLY, not a proof.
struct UnifiedFieldSphereRange { float lo, hi; };
struct UnifiedFieldSphereTriple { UnifiedFieldSphereRange x,y,z; };

bool UnifiedFieldSphereSupported(float x)
{
    const uint magnitude = asuint(x)&0x7fffffffu;
    return magnitude == 0u || (magnitude >= 0x00800000u && magnitude < 0x7f800000u);
}

float UnifiedFieldSphereDown(float x)
{
    const uint bits = asuint(x);
    const uint magnitude = bits&0x7fffffffu;
    if (magnitude < 0x00800000u) return -asfloat(0x00800000u);
    if ((bits&0x80000000u) != 0u) return asfloat(bits+1u);
    if (magnitude == 0x00800000u) return 0.0f;
    return asfloat(bits-1u);
}

float UnifiedFieldSphereUp(float x) { return -UnifiedFieldSphereDown(-x); }

UnifiedFieldSphereRange UnifiedFieldSphereValue(float v)
{
    UnifiedFieldSphereRange r={v,v};
    return r;
}

UnifiedFieldSphereRange UnifiedFieldSphereNeg(UnifiedFieldSphereRange v)
{
    UnifiedFieldSphereRange r={-v.hi,-v.lo};
    return r;
}

bool UnifiedFieldSphereZero(UnifiedFieldSphereRange a) { return a.lo == 0.0f && a.hi == 0.0f; }

UnifiedFieldSphereRange UnifiedFieldSphereAdd(UnifiedFieldSphereRange a,UnifiedFieldSphereRange b)
{
    if (UnifiedFieldSphereZero(a)) return b;
    if (UnifiedFieldSphereZero(b)) return a;
    precise float lo=a.lo+b.lo;
    precise float hi=a.hi+b.hi;
    UnifiedFieldSphereRange r={UnifiedFieldSphereDown(lo),UnifiedFieldSphereUp(hi)};
    return r;
}

UnifiedFieldSphereRange UnifiedFieldSphereMul(UnifiedFieldSphereRange a,UnifiedFieldSphereRange b)
{
    if (UnifiedFieldSphereZero(a) || UnifiedFieldSphereZero(b)) return UnifiedFieldSphereValue(0.0f);
    precise float x=a.lo*b.lo;
    precise float y=a.lo*b.hi;
    precise float z=a.hi*b.lo;
    precise float w=a.hi*b.hi;
    UnifiedFieldSphereRange r={UnifiedFieldSphereDown(min(min(x,y),min(z,w))),
                               UnifiedFieldSphereUp(max(max(x,y),max(z,w)))};
    return r;
}

UnifiedFieldSphereRange UnifiedFieldSphereSq(UnifiedFieldSphereRange a)
{
    if (UnifiedFieldSphereZero(a)) return a;
    precise float x=a.lo*a.lo;
    precise float y=a.hi*a.hi;
    UnifiedFieldSphereRange r={a.lo <= 0.0f && a.hi >= 0.0f ? 0.0f : max(0.0f,UnifiedFieldSphereDown(min(x,y))),
                               UnifiedFieldSphereUp(max(x,y))};
    return r;
}

UnifiedFieldSphereTriple UnifiedFieldSphereTripleValue(float3 v)
{
    UnifiedFieldSphereTriple r={UnifiedFieldSphereValue(v.x),UnifiedFieldSphereValue(v.y),UnifiedFieldSphereValue(v.z)};
    return r;
}

UnifiedFieldSphereTriple UnifiedFieldSphereOffset(UnifiedFieldSphereTriple a,UnifiedFieldSphereTriple d,float t)
{
    const UnifiedFieldSphereRange w=UnifiedFieldSphereValue(t);
    UnifiedFieldSphereTriple r={UnifiedFieldSphereAdd(a.x,UnifiedFieldSphereMul(w,d.x)),
                                UnifiedFieldSphereAdd(a.y,UnifiedFieldSphereMul(w,d.y)),
                                UnifiedFieldSphereAdd(a.z,UnifiedFieldSphereMul(w,d.z))};
    return r;
}

UnifiedFieldSphereRange UnifiedFieldSphereLengthSquared(UnifiedFieldSphereTriple p)
{
    return UnifiedFieldSphereAdd(UnifiedFieldSphereAdd(UnifiedFieldSphereSq(p.x),UnifiedFieldSphereSq(p.y)),
                                UnifiedFieldSphereSq(p.z));
}

UnifiedFieldSphereRange UnifiedFieldSphereDot(UnifiedFieldSphereTriple u,UnifiedFieldSphereTriple v)
{
    return UnifiedFieldSphereAdd(UnifiedFieldSphereAdd(UnifiedFieldSphereMul(u.x,v.x),UnifiedFieldSphereMul(u.y,v.y)),
                                UnifiedFieldSphereMul(u.z,v.z));
}

UnifiedFieldSphereTriple UnifiedFieldSphereCross(UnifiedFieldSphereTriple u,UnifiedFieldSphereTriple v)
{
    UnifiedFieldSphereTriple r={UnifiedFieldSphereAdd(UnifiedFieldSphereMul(u.y,v.z),UnifiedFieldSphereNeg(UnifiedFieldSphereMul(u.z,v.y))),
                                UnifiedFieldSphereAdd(UnifiedFieldSphereMul(u.z,v.x),UnifiedFieldSphereNeg(UnifiedFieldSphereMul(u.x,v.z))),
                                UnifiedFieldSphereAdd(UnifiedFieldSphereMul(u.x,v.y),UnifiedFieldSphereNeg(UnifiedFieldSphereMul(u.y,v.x)))};
    return r;
}

int UnifiedFieldSphereSign(UnifiedFieldSphereTriple p,UnifiedFieldSphereRange r2)
{
    const UnifiedFieldSphereRange f=UnifiedFieldSphereAdd(UnifiedFieldSphereLengthSquared(p),UnifiedFieldSphereNeg(r2));
    return f.lo > 0.0f ? 1 : f.hi < 0.0f ? -1 : 0;
}

bool UnifiedFieldSphereCheckVector(float3 v,float cap)
{
    return UnifiedFieldSphereSupported(v.x)&&UnifiedFieldSphereSupported(v.y)&&UnifiedFieldSphereSupported(v.z)&&
           all(abs(v)<=cap);
}

UnifiedFieldSphereResult UnifiedFieldSphereReport(uint status)
{
    UnifiedFieldSphereResult r={float4(0,0,0,0),0.0f,0.0f,0u,status};
    return r;
}

UnifiedFieldSphereResult UnifiedFieldFirstSphere(StructuredBuffer<UnifiedFieldNode> nodes,UnifiedFieldSphereQuery query)
{
    uint actualCount,stride;
    nodes.GetDimensions(actualCount,stride);
    if (stride!=48u || query.program.y==0u || query.program.x>=actualCount ||
        query.program.y>actualCount-query.program.x)
        return UnifiedFieldSphereReport(UnifiedFieldSphereInvalid);
    if (query.program.y!=1u)
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnsupported);
    const UnifiedFieldNode node=nodes[query.program.x];
    if (node.meta.x!=UnifiedFieldSphereOp)
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnsupported);
    // A single packed sphere already lives in the caller's local-world
    // metric. Nonuniform transforms and general graphs use a different path.
    const float3 origin=query.originMin.xyz, direction=query.directionMax.xyz, center=node.a.xyz;
    const float start=query.originMin.w, stop=query.directionMax.w, radius=node.a.w;
    const float maxWidth=query.tolerance.x;
    const float3 dAbs=abs(direction);
    if (!UnifiedFieldSphereCheckVector(origin,65536.0f) || !UnifiedFieldSphereCheckVector(center,65536.0f) ||
        !UnifiedFieldSphereCheckVector(direction,4096.0f) || max(dAbs.x,max(dAbs.y,dAbs.z))<1.0f/4096.0f ||
        !UnifiedFieldSphereSupported(start) || !UnifiedFieldSphereSupported(stop) ||
        !UnifiedFieldSphereSupported(maxWidth) || !UnifiedFieldSphereSupported(radius) ||
        !(radius>=1.0f/4096.0f && radius<=65536.0f && start>=0.0f && stop>=start && stop<=65536.0f) ||
        !(maxWidth>0.0f && maxWidth<=1.0f))
        return UnifiedFieldSphereReport(UnifiedFieldSphereInvalid);

    const UnifiedFieldSphereTriple d=UnifiedFieldSphereTripleValue(direction);
    const UnifiedFieldSphereTriple negativeCenter=UnifiedFieldSphereTripleValue(-center);
    UnifiedFieldSphereTriple m={UnifiedFieldSphereAdd(UnifiedFieldSphereValue(origin.x),negativeCenter.x),
                                UnifiedFieldSphereAdd(UnifiedFieldSphereValue(origin.y),negativeCenter.y),
                                UnifiedFieldSphereAdd(UnifiedFieldSphereValue(origin.z),negativeCenter.z)};
    const UnifiedFieldSphereRange r2=UnifiedFieldSphereSq(UnifiedFieldSphereValue(radius));
    const UnifiedFieldSphereTriple initial=UnifiedFieldSphereOffset(m,d,start);
    const UnifiedFieldSphereTriple terminal=UnifiedFieldSphereOffset(m,d,stop);
    const int initialSign=UnifiedFieldSphereSign(initial,r2), terminalSign=UnifiedFieldSphereSign(terminal,r2);
    if (initialSign==0)
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    const UnifiedFieldSphereRange initialDerivative=UnifiedFieldSphereDot(initial,d);
    const UnifiedFieldSphereRange terminalDerivative=UnifiedFieldSphereDot(terminal,d);
    if ((initialSign>0 && initialDerivative.lo>=0.0f) ||
        (terminalSign>0 && terminalDerivative.hi<=0.0f) ||
        (initialSign<0 && terminalSign<0))
        return UnifiedFieldSphereReport(UnifiedFieldSphereMiss);

    const UnifiedFieldSphereRange discriminant=UnifiedFieldSphereAdd(
        UnifiedFieldSphereMul(UnifiedFieldSphereLengthSquared(d),r2),
        UnifiedFieldSphereNeg(UnifiedFieldSphereLengthSquared(UnifiedFieldSphereCross(m,d))));
    if (discriminant.hi < 0.0f)
        return UnifiedFieldSphereReport(UnifiedFieldSphereMiss);

    // Stable provisional roots, based on the factored sphere discriminant
    // and q; the proof below is independent of the precision of this estimate.
    // See Haines, Gunther and Akenine-Moller, Ray Tracing Gems, chapter 7.
    const float3 approxM=origin-center;
    const float3 perp=cross(approxM,direction);
    const float a=dot(direction,direction), b=dot(approxM,direction);
    const float c=dot(approxM,approxM)-radius*radius;
    const float disc=a*(radius*radius)-dot(perp,perp);
    if (!(disc>0.0f))
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    const float root=sqrt(disc);
    const float q=-b+(b<0.0f?root:-root);
    if (!UnifiedFieldFinite(q) || q==0.0f || !(a>0.0f))
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    const float first=q/a, second=c/q;
    const float guess=initialSign>0 ? min(first,second) : max(first,second);
    if (!UnifiedFieldSphereSupported(guess))
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    precise float lo=max(start,guess-maxWidth*0.25f);
    precise float hi=min(stop,guess+maxWidth*0.25f);
    if (!(lo<hi) || !(UnifiedFieldSphereUp(hi-lo)<=maxWidth))
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    const UnifiedFieldSphereTriple left=UnifiedFieldSphereOffset(m,d,lo);
    const UnifiedFieldSphereTriple right=UnifiedFieldSphereOffset(m,d,hi);
    if (UnifiedFieldSphereSign(left,r2)!=initialSign || UnifiedFieldSphereSign(right,r2)!=-initialSign)
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    // The derivative is strictly increasing. If its upper bound at hi is
    // negative, an entry bracket has no earlier crossing. For an exit, the
    // certified negative value at start guarantees the ray starts inside a
    // convex negative region; the negative-to-positive crossing is first.
    if (initialSign>0 && !(UnifiedFieldSphereDot(right,d).hi<0.0f))
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    [unroll] for (uint i=0u;i<8u;++i)
    {
        precise float mid=lo+(hi-lo)*0.5f;
        if (!(mid>lo && mid<hi))
            break;
        const int side=UnifiedFieldSphereSign(UnifiedFieldSphereOffset(m,d,mid),r2);
        if (side==0)
            break;
        if (side==initialSign) lo=mid;
        else hi=mid;
    }
    precise float t=lo+(hi-lo)*0.5f;
    const float3 normalVector=(origin-center)+direction*t;
    if (!UnifiedFieldFinite3(normalVector) || !any(abs(normalVector)>0.0f))
        return UnifiedFieldSphereReport(UnifiedFieldSphereUnresolved);
    UnifiedFieldSphereResult result={float4(normalize(normalVector),t),lo,hi,node.meta.y,UnifiedFieldSphereHit};
    return result;
}

// The caller resolves authored material separately from the discrete field
// ID (returned in hit.material). A caller-supplied proof in materialInput is
// ignored; this adapter can only publish a solver-proved bracket.
uint UnifiedFieldTrySphereGBuffer(StructuredBuffer<UnifiedFieldNode> nodes, UnifiedFieldSphereQuery ray,
                                 UnifiedFieldGBufferQuery materialInput,float4x4 view,float4x4 jitteredProjection,
                                 out UnifiedFieldSphereResult hit,inout UnifiedFieldGBufferPayload gbuffer,
                                 inout float4 projected)
{
    hit=UnifiedFieldFirstSphere(nodes,ray);
    if (hit.status!=UnifiedFieldSphereHit)
        return UnifiedFieldGBufferNoGeometry;
    materialInput.originMin=float4(ray.originMin.xyz,hit.lower);
    materialInput.directionMax=float4(ray.directionMax.xyz,hit.upper);
    materialInput.normalT=hit.normalT;
    materialInput.certificate=float4(ray.tolerance.x,0,0,0);
    materialInput.proof=uint4(UnifiedFieldGBufferIsolatedFirstBracket,0,0,0);
    return UnifiedFieldTryGBuffer(materialInput,view,jitteredProjection,gbuffer,projected);
}

#endif
