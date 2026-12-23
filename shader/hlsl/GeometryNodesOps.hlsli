// Geometry Nodes の命令番号。C++（source/geometrynodes/geoprogram.h）と HLSL の両方がこのファイルを読む。
// #define 以外を書かないこと。番号は GPU へ送る命令列に入るので、変えるときは両側を作り直す。
#ifndef GEOMETRY_NODES_OPS
#define GEOMETRY_NODES_OPS

#define GEO_OP_CONST 0u        // P[0..3]
#define GEO_OP_POSITION 1u
#define GEO_OP_NORMAL 2u
#define GEO_OP_INDEX 3u
#define GEO_OP_INPUT 4u        // Table = 入力配列の番号

#define GEO_OP_ADD 10u
#define GEO_OP_SUB 11u
#define GEO_OP_MUL 12u
#define GEO_OP_DIV 13u         // 0 で割ると 0
#define GEO_OP_MIN 14u
#define GEO_OP_MAX 15u
#define GEO_OP_POW 16u
#define GEO_OP_MOD 17u         // 床関数の剰余（負の値でも周期が続く）
#define GEO_OP_ATAN2 18u
#define GEO_OP_MULADD 19u
#define GEO_OP_ABS 20u
#define GEO_OP_FLOOR 21u
#define GEO_OP_CEIL 22u
#define GEO_OP_FRACT 23u
#define GEO_OP_SQRT 24u
#define GEO_OP_SIN 25u
#define GEO_OP_COS 26u
#define GEO_OP_TAN 27u
#define GEO_OP_EXP 28u
#define GEO_OP_LOG 29u
#define GEO_OP_SIGN 30u
#define GEO_OP_ROUND 31u
#define GEO_OP_ASIN 32u
#define GEO_OP_ACOS 33u
#define GEO_OP_CLAMP 34u
#define GEO_OP_MIX 35u         // lerp(A, B, C)
#define GEO_OP_SMOOTHSTEP 36u  // smoothstep(A, B, C)
#define GEO_OP_LESS 37u
#define GEO_OP_LESS_EQUAL 38u
#define GEO_OP_EQUAL 39u       // |A - B| <= P[0]
#define GEO_OP_AND 40u
#define GEO_OP_OR 41u
#define GEO_OP_XOR 42u
#define GEO_OP_NOT 43u
#define GEO_OP_SELECT 44u      // C.x > 0 ? B : A
#define GEO_OP_DOT 45u
#define GEO_OP_CROSS 46u
#define GEO_OP_LENGTH 47u
#define GEO_OP_NORMALIZE 48u
#define GEO_OP_SPLAT 49u
#define GEO_OP_COMPONENT 50u   // A[P[0]]
#define GEO_OP_COMBINE 51u     // (A.x, B.x, C.x)
#define GEO_OP_AVERAGE 52u     // Vector -> Float
#define GEO_OP_LUMINANCE 53u   // Color -> Float
#define GEO_OP_ROTATE 54u      // A を XYZ オイラー角 B で回す
#define GEO_OP_TO_BOOL 55u
#define GEO_OP_ANY 56u         // Vector -> Bool
#define GEO_OP_OPAQUE 57u      // xyz を写し、w = 1

#define GEO_OP_NOISE 60u       // A = 位置。P = basis, fractal, octaves, seed, lacunarity, gain, offset
#define GEO_OP_CURL 61u        // A = 位置。P[3] = seed
#define GEO_OP_RANDOM 62u      // A.x = ID, B.x = seed。xyzw が [0, 1)
#define GEO_OP_RAMP 63u        // A.x を [0, 1] として表 Table を線形補間（256 要素）

#define GEO_OP_SD_SPHERE 80u
#define GEO_OP_SD_BOX 81u      // P[0..2] = 半分の寸法, P[3] = 角丸
#define GEO_OP_SD_CAPSULE 82u  // P[0] = 直線部の半分, P[1] = 半径
#define GEO_OP_SD_TORUS 83u
#define GEO_OP_SD_CYLINDER 84u // P[0] = 半径, P[1] = 高さの半分
#define GEO_OP_SD_PLANE 85u    // P[0..2] = 法線, P[3] = 距離
#define GEO_OP_SD_UNION 86u    // P[0] = なめらかさ
#define GEO_OP_SD_INTERSECT 87u
#define GEO_OP_SD_SUBTRACT 88u
#define GEO_OP_SD_GRID 89u     // 格子の標本化。Table = 格子番号
#define GEO_OP_P_REPEAT 90u    // P[0..2] = 間隔（0 = 繰り返さない）, P[3..5] = 片側の個数（負 = 無限）
#define GEO_OP_P_TWIST 91u     // P[0] = Y 1 単位あたりの角度
#define GEO_OP_P_BEND 92u      // P[0] = X 1 単位あたりの角度
#define GEO_OP_P_AFFINE 93u    // P[0..11] = 4x3 行列

#define GEO_LUT_SIZE 256u
#define GEO_MAX_REGISTERS 32u
#define GEO_MAX_INSTRUCTIONS 512u

#endif
