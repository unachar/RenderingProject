// Independent fixture geometry in metres: a small scaled chart of the actual
// EarthLike relief function, not an unbounded ocean or full planet. The same
// raw 32-byte vertex stream is used by both the raster and the refracted ray.
std::vector<R::Vertex> TerrainPatch()
{
    std::vector<R::Vertex> out;
    auto vertex=[](unsigned x,unsigned y,F4 rgb) {
        const double px=-7.05+1.59*x, py=-3.91+1.11*y;
        const double elevation=PlanetRelief::EarthLike({1,.065*px,.10*py},23);
        // Compress kilometres of sampled relief to metres for this optical test.
        const float z=float(8.05-.00035*elevation);
        // Mild vertex gradients make a correct barycentric sample observable.
        rgb[0]+=float(x)*.022f; rgb[1]+=float(y)*.031f;
        return R::Vertex{{float(px),float(py),z,0},rgb};
    };
    float lo=24,hi=0;
    for(unsigned y=0;y<7;++y) for(unsigned x=0;x<9;++x) {
        if(x==5 && y>0 && y<6) continue; // Actual holes in both mesh consumers.
        F4 color=((x+2*y)%3==0)?Blue:Red;
        auto a=vertex(x,y,color),b=vertex(x+1,y,color),c=vertex(x,y+1,color),d=vertex(x+1,y+1,color);
        lo=std::min({lo,a.position[2],b.position[2],c.position[2],d.position[2]});
        hi=std::max({hi,a.position[2],b.position[2],c.position[2],d.position[2]});
        if((x+y)%2==0) out.insert(out.end(),{a,b,c,c,b,d});
        else out.insert(out.end(),{a,d,c,a,b,d});
    }
    Require(lo>5.25f && hi-lo>.4f,"Expected non-planar submerged relief");
    // A tilted, partially overhanging rock above the floor; nearest-hit wins
    // instead of the first valid triangle in the buffer.
    const F4 rock{.14f,3.4f,.72f,1};
    out.insert(out.end(),{R::Vertex{{-1.27f,-1.35f,6.12f,0},rock},
                          R::Vertex{{2.19f,-.82f,5.64f,0},rock},
                          R::Vertex{{.29f,1.79f,6.34f,0},rock}});
    return out;
}
struct TerrainHit { F4 rgb{}; double distance=24; unsigned hits=0; };
TerrainHit TraceTerrain(const std::vector<R::Vertex>& mesh,D3 origin,D3 dir)
{
    // Ray/plane followed by projected XY oriented areas, in double. Independent
    // of the GPU's Moller-Trumbore algorithm. This oracle's chart is a height
    // field plus one overhang; it has no triangles with zero projected area.
    TerrainHit best;
    auto orient=[](D3 a,D3 b,D3 c){return (b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);};
    for(size_t i=0;i<mesh.size();i+=3) {
        auto a=R::AsD3(mesh[i].position), b=R::AsD3(mesh[i+1].position), c=R::AsD3(mesh[i+2].position);
        const auto ab=R::Add(b,R::Mul(a,-1)), ac=R::Add(c,R::Mul(a,-1));
        auto normal=R::A::Cross(ab,ac);
        double denom=R::Dot(normal,dir), area=orient(a,b,c);
        if(std::abs(denom)<1e-12 || area==0) continue;
        double t=R::Dot(normal,R::Add(a,R::Mul(origin,-1)))/denom;
        if(!(t>0 && t<24)) continue;
        auto pt=R::Add(origin,R::Mul(dir,t));
        double u=orient(a,pt,c)/area, v=orient(a,b,pt)/area;
        if(u<0 || v<0 || u+v>1) continue;
        ++best.hits;
        if(t>=best.distance) continue;
        best.distance=t;
        for(unsigned k=0;k<4;++k)
            best.rgb[k]=float((1-u-v)*mesh[i].color[k]+u*mesh[i+1].color[k]+v*mesh[i+2].color[k]);
    }
    return best;
}
