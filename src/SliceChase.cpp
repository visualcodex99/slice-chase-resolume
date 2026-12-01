// =====================================================================================
//  CODICE Slice Chase  -  FFGL effect for Resolume Arena / Avenue 7.3.1+
//  CODICE VISUAL - David Salinas
//
//  Chases slices over the layer image, BPM synced, with trail (decay) per slice.
//  Shapes: Horizontal, Vertical, Diagonal, Radial, Sweep, Spiral, Center Out H/V,
//          Box, Diamond, Grid, Hex Cells, Hex Rings
//  Orders: Forward, Reverse, Ping-Pong, Random, Shuffle
//
//  Single-file plugin: the GitHub workflow drops it into the FFGL SDK and builds it.
// =====================================================================================
#include <FFGLSDK.h>
#include <chrono>
#include <cmath>

using namespace ffglex;

// ---------------------------------------------------------------- parameters
enum ParamIndex : FFUInt32
{
	PT_SHAPE = 0,
	PT_ORDER,
	PT_MOTION,
	PT_SYNC,
	PT_SPEED,
	PT_SLICES,
	PT_WIDTH,
	PT_TRAIL,
	PT_SOFTNESS,
	PT_GAP,
	PT_ROTATION,
	PT_CENTER_X,
	PT_CENTER_Y,
	PT_OFFSET,
	PT_FLOOR,
	PT_INVERT,
	PT_RESTART,
	PT_COUNT
};

static const char* kShapeNames[] = {
	"Horizontal", "Vertical", "Diagonal", "Radial", "Sweep", "Spiral", "Center Out H",
	"Center Out V", "Box", "Diamond", "Grid", "Hex Cells", "Hex Rings"
};
static const unsigned int kNumShapes = sizeof( kShapeNames ) / sizeof( kShapeNames[ 0 ] );

static const char* kOrderNames[] = { "Forward", "Reverse", "Ping-Pong", "Random", "Shuffle" };
static const unsigned int kNumOrders = sizeof( kOrderNames ) / sizeof( kOrderNames[ 0 ] );

static const char* kMotionNames[] = { "Step", "Smooth" };
static const unsigned int kNumMotions = 2;

// Beats per chase step for every sync option (index 0 = Free, uses Free Speed)
static const char* kSyncNames[]          = { "Free", "1/16", "1/8", "1/4", "1/2", "1 Bar", "2 Bars", "4 Bars" };
static const double kBeatsPerStep[]      = { 0.0, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0 };
static const unsigned int kNumSyncs      = sizeof( kSyncNames ) / sizeof( kSyncNames[ 0 ] );

// ---------------------------------------------------------------- shaders
static const char _vertexShaderCode[] = R"(#version 410 core
uniform vec2 MaxUV;

layout( location = 0 ) in vec4 vPosition;
layout( location = 1 ) in vec2 vUV;

out vec2 uv;

void main()
{
	gl_Position = vPosition;
	uv = vUV * MaxUV;
}
)";

static const char _fragmentShaderCode[] = R"(#version 410 core
uniform sampler2D InputTexture;
uniform vec2  MaxUV;
uniform vec2  Resolution;
uniform float PosInt;      // integer part of the chase position (in steps)
uniform float PosFrac;     // fractional part
uniform float OffsetFrac;  // 0..1 of a full cycle
uniform float ShapeF;
uniform float OrderF;
uniform float SmoothF;
uniform float SlicesF;
uniform float Width;       // slices lit at once (>=1)
uniform float Trail;       // decay length in steps
uniform float Softness;
uniform float Gap;
uniform float Rotation;    // radians
uniform vec2  Center;
uniform float FloorLevel;
uniform float InvertF;

in vec2 uv;
out vec4 fragColor;

const float TAU = 6.28318530718;

// integer helpers that are well defined for negative values (b > 0)
int imod( int a, int b )
{
	if( a >= 0 ) return a - b * ( a / b );
	int p = -a;
	int r = p - b * ( p / b );
	return r == 0 ? 0 : b - r;
}
int fdiv( int a, int b )
{
	if( a >= 0 ) return a / b;
	int p = -a;
	return -( ( p + b - 1 ) / b );
}

uint hashu( uint x )
{
	x ^= x >> 16u; x *= 0x7feb352du;
	x ^= x >> 15u; x *= 0x846ca68bu;
	x ^= x >> 16u;
	return x;
}

int gcd( int a, int b )
{
	for( int i = 0; i < 48; i++ )
	{
		if( b == 0 ) break;
		int t = a - b * ( a / b );
		a = b;
		b = t;
	}
	return a;
}

vec2 rot( vec2 p, float a )
{
	float s = sin( a ), c = cos( a );
	return vec2( c * p.x - s * p.y, s * p.x + c * p.y );
}

// Pointy-top hex tiling: xy = local offset, zw = cell id (center = id * s)
const vec2 HS = vec2( 1.0, 1.7320508 );
vec4 hexCell( vec2 p )
{
	vec4 hC = floor( vec4( p, p - vec2( 0.5, 1.0 ) ) / HS.xyxy ) + 0.5;
	vec4 h  = vec4( p - hC.xy * HS, p - ( hC.zw + 0.5 ) * HS );
	return dot( h.xy, h.xy ) < dot( h.zw, h.zw ) ? vec4( h.xy, hC.xy ) : vec4( h.zw, hC.zw + 0.5 );
}
float hexEdge( vec2 l ) // 0 at border .. 0.5 at center
{
	vec2 a = abs( l );
	return 0.5 - max( dot( a, HS * 0.5 ), a.x );
}

float maxRadius( vec2 c, float aspect )
{
	vec2 k = vec2( aspect, 1.0 );
	float r = length( ( vec2( 0.0, 0.0 ) - c ) * k );
	r = max( r, length( ( vec2( 1.0, 0.0 ) - c ) * k ) );
	r = max( r, length( ( vec2( 0.0, 1.0 ) - c ) * k ) );
	r = max( r, length( ( vec2( 1.0, 1.0 ) - c ) * k ) );
	return max( r, 1e-4 );
}

// Evaluate the slice layout of a pixel.
//  c     : continuous coordinate 0..1 along the chase (only for continuous shapes)
//  idx   : slice index, count: number of slices
//  edge  : distance to the slice border (0 border .. 0.5 middle)
//  cont  : shape supports Smooth motion
void evalShape( int shape, vec2 uvn, float aspect, int N,
                out float c, out int idx, out int count, out float edge, out bool cont )
{
	cont  = true;
	count = N;
	c     = 0.0;
	idx   = 0;
	edge  = 0.5;

	vec2 pc = ( uvn - 0.5 ) * vec2( aspect, 1.0 );    // screen centered
	vec2 pk = ( uvn - Center ) * vec2( aspect, 1.0 ); // centered on Center X/Y
	float hx = 0.5 * aspect;

	if( shape <= 2 || shape == 6 || shape == 7 )
	{
		vec2 dir = vec2( 1.0, 0.0 );                          // Horizontal: left -> right
		if( shape == 1 || shape == 7 ) dir = vec2( 0.0, -1.0 ); // Vertical: top -> bottom
		if( shape == 2 ) dir = normalize( vec2( 1.0, -1.0 ) );  // Diagonal
		dir = rot( dir, -Rotation );
		float ext = abs( dir.x ) * hx + abs( dir.y ) * 0.5;
		float d   = dot( pc, dir ) / ext;
		c = ( shape == 6 || shape == 7 ) ? abs( d ) : d * 0.5 + 0.5;
	}
	else if( shape == 3 ) // Radial rings
	{
		c = length( pk ) / maxRadius( Center, aspect );
	}
	else if( shape == 4 ) // Sweep (radar, clockwise from 12 o'clock)
	{
		vec2 q = rot( pk, Rotation );
		c = fract( 0.25 - atan( q.y, q.x ) / TAU );
	}
	else if( shape == 5 ) // Spiral
	{
		vec2 q  = rot( pk, Rotation );
		float a = fract( 0.25 - atan( q.y, q.x ) / TAU );
		c = fract( a + 1.5 * length( pk ) / maxRadius( Center, aspect ) );
	}
	else if( shape == 8 || shape == 9 ) // Box / Diamond
	{
		vec2 q   = rot( pk, Rotation );
		float mx = max( max( Center.x, 1.0 - Center.x ) * aspect, 1e-4 );
		float my = max( max( Center.y, 1.0 - Center.y ), 1e-4 );
		c = ( shape == 8 ) ? max( abs( q.x ) / mx, abs( q.y ) / my )
		                   : 0.5 * ( abs( q.x ) / mx + abs( q.y ) / my );
	}
	else if( shape == 10 ) // Grid
	{
		cont = false;
		int cols = N;
		int rows = max( 1, int( floor( float( N ) / aspect + 0.5 ) ) );
		vec2 g   = uvn * vec2( float( cols ), float( rows ) );
		ivec2 gi = ivec2( clamp( floor( g ), vec2( 0.0 ), vec2( float( cols - 1 ), float( rows - 1 ) ) ) );
		vec2 gf  = fract( g );
		idx   = ( rows - 1 - gi.y ) * cols + gi.x; // raster order from top-left
		count = cols * rows;
		edge  = min( min( gf.x, 1.0 - gf.x ), min( gf.y, 1.0 - gf.y ) );
		return;
	}
	else // 11 Hex Cells, 12 Hex Rings
	{
		cont = false;
		float ymax = float( N ) / aspect;
		vec2 hp    = vec2( uvn.x * float( N ), uvn.y * ymax ); // N hex columns across
		vec4 h     = hexCell( hp );
		edge       = clamp( hexEdge( h.xy ), 0.0, 0.5 );
		if( shape == 11 )
		{
			int ix    = int( floor( h.z * 2.0 + 0.01 ) );
			int iy    = int( floor( h.w * 2.0 + 0.01 ) );
			int colsH = N + 2;
			int rowsH = int( ceil( 2.0 * ymax / HS.y ) ) + 3;
			int row   = clamp( iy, 0, rowsH - 1 );
			int col   = clamp( fdiv( ix, 2 ) + 1, 0, colsH - 1 );
			idx   = ( rowsH - 1 - row ) * colsH + col;
			count = colsH * rowsH;
		}
		else
		{
			vec4 hc  = hexCell( vec2( Center.x * float( N ), Center.y * ymax ) );
			vec2 d   = h.zw * HS - hc.zw * HS;
			float q  = d.x - d.y * 0.57735027;
			float r  = d.y * 1.15470054;
			idx      = int( floor( ( abs( q ) + abs( r ) + abs( q + r ) ) * 0.5 + 0.5 ) );
			float mr = maxRadius( Center, aspect ) * float( N ) / aspect;
			count    = int( ceil( mr * 1.155 ) ) + 1;
			idx      = min( idx, count - 1 );
		}
		return;
	}

	c     = clamp( c, 0.0, 0.99999 );
	float x = c * float( N );
	idx   = int( floor( x ) );
	float f = fract( x );
	edge  = min( f, 1.0 - f );
}

float envelope( float e, float W )
{
	if( e < W ) return 1.0;
	if( Trail <= 0.0 ) return 0.0;
	float t = clamp( 1.0 - ( e - W ) / Trail, 0.0, 1.0 );
	return t * t;
}

void main()
{
	vec2 uvn     = uv / MaxUV;
	float aspect = Resolution.x / max( Resolution.y, 1.0 );
	int N        = max( 1, int( SlicesF + 0.5 ) );
	int shape    = int( ShapeF + 0.5 );
	int order    = int( OrderF + 0.5 );
	float W      = max( Width, 1.0 );

	float c; int idx; int count; float edge; bool cont;
	evalShape( shape, uvn, aspect, N, c, idx, count, edge, cont );
	count = max( count, 1 );

	// position (integer + fraction kept apart for precision over long shows)
	float offs = OffsetFrac * float( count );
	float pf   = PosFrac + offs;
	int   T    = int( PosInt ) + int( floor( pf ) );
	float fr   = fract( pf );

	float lit      = 0.0;
	float edgeMask = 1.0;

	if( SmoothF > 0.5 && cont && order <= 2 )
	{
		// ---------- Smooth: continuous head, analytic elapsed time
		float Nf = float( count );
		float o  = c * Nf;
		float e;
		if( order == 0 )
		{
			float tm = float( imod( T, count ) ) + fr;
			e = mod( tm - o, Nf );
		}
		else if( order == 1 )
		{
			float tm = float( imod( T, count ) ) + fr;
			e = mod( tm + o, Nf );
		}
		else
		{
			float P  = 2.0 * Nf;
			float tm = float( imod( T, 2 * count ) ) + fr;
			e = min( mod( tm - o, P ), mod( tm - ( P - o ), P ) );
		}
		float s    = Softness * W * 0.5;
		float body = 1.0 - smoothstep( W - s - 1e-4, W, e );
		float tail = ( Trail > 0.0 && e >= W ) ? envelope( e, W ) : 0.0;
		lit = max( body, tail );
		if( s > 0.0 ) lit *= smoothstep( 0.0, s, e ); // soft leading edge
		if( Gap > 0.0 ) edgeMask = smoothstep( Gap * 0.5, Gap * 0.5 + 1e-3, edge );
	}
	else
	{
		// ---------- Step: walk back through recent steps, newest first
		int K      = min( int( ceil( W + Trail ) ) + 1, 64 );
		int lastCy = -2147483647;
		int sa     = 1;
		int sb     = 0;
		for( int k = 0; k < 64; k++ )
		{
			if( k >= K ) break;
			int t    = T - k;
			int head = 0;
			if( order == 0 )
				head = imod( t, count );
			else if( order == 1 )
				head = count - 1 - imod( t, count );
			else if( order == 2 )
			{
				if( count > 1 )
				{
					int P = 2 * count - 2;
					int m = imod( t, P );
					head  = m < count ? m : P - m;
				}
			}
			else if( order == 3 )
				head = int( hashu( uint( t ) * 747796405u + 2891336453u ) % uint( count ) );
			else
			{
				// Shuffle: every cycle visits all slices once, in a new order (affine permutation)
				int cy = fdiv( t, count );
				if( cy != lastCy )
				{
					lastCy = cy;
					uint h = hashu( uint( cy ) * 2654435761u + 97u );
					sa     = 1 + int( h % uint( max( count - 1, 1 ) ) );
					for( int g = 0; g < 64; g++ )
					{
						if( count <= 1 || gcd( sa, count ) == 1 ) break;
						sa = sa % count + 1;
					}
					sb = int( hashu( h + 13u ) % uint( count ) );
				}
				head = imod( sa * imod( t, count ) + sb, count );
			}
			if( head == idx )
			{
				lit = envelope( float( k ) + fr, W );
				break;
			}
		}
		edgeMask = smoothstep( Gap * 0.5, Gap * 0.5 + Softness * 0.5 + 1e-4, edge );
	}

	float m = lit * edgeMask;
	if( InvertF > 0.5 ) m = 1.0 - m;
	m = FloorLevel + ( 1.0 - FloorLevel ) * m;

	// Input is premultiplied: scaling all channels keeps it valid
	fragColor = texture( InputTexture, uv ) * m;
}
)";

// ---------------------------------------------------------------- plugin class
class SliceChaseFX : public CFFGLPlugin
{
public:
	SliceChaseFX();
	~SliceChaseFX() override {}

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int index, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	void SetBeatInfo( float bpm, float barPhase ) override;

private:
	void AddRanged( unsigned int index, const char* name, unsigned int type, float def, float mn, float mx );
	void AddOption( unsigned int index, const char* name, const char* const* names, unsigned int n, float def );

	FFGLShader shader;
	FFGLScreenQuad quad;

	float params[ PT_COUNT ];

	// beat tracking
	bool haveBeat      = false;
	float hostBpm      = 120.0f;
	float lastBarPhase = 0.0f;
	double barCount    = 0.0;
	double internalBeats = 0.0;

	// free running
	double freePos  = 0.0;
	double posShift = 0.0; // set by Restart so the chase starts at slice 0
	bool restartArmed = false;
	int lastSync      = -1;

	bool clockStarted = false;
	std::chrono::steady_clock::time_point lastTick;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< SliceChaseFX >,
	"CVSC",                         // unique ID (4 chars)
	"CODICE Slice Chase",           // name shown in Resolume
	2,                              // API major
	1,                              // API minor
	1,                              // plugin major
	0,                              // plugin minor
	FF_EFFECT,
	"BPM synced slice chase with presets and trail",
	"CODICE VISUAL - David Salinas"
);

SliceChaseFX::SliceChaseFX()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	for( unsigned int i = 0; i < PT_COUNT; i++ )
		params[ i ] = 0.0f;

	AddOption( PT_SHAPE, "Shape", kShapeNames, kNumShapes, 0.0f );
	AddOption( PT_ORDER, "Order", kOrderNames, kNumOrders, 0.0f );
	AddOption( PT_MOTION, "Motion", kMotionNames, kNumMotions, 0.0f );
	AddOption( PT_SYNC, "BPM Sync", kSyncNames, kNumSyncs, 3.0f ); // 1/4 = one step per beat

	AddRanged( PT_SPEED, "Free Speed", FF_TYPE_STANDARD, 4.0f, 0.0f, 30.0f ); // steps / second
	AddRanged( PT_SLICES, "Slices", FF_TYPE_INTEGER, 8.0f, 1.0f, 64.0f );
	AddRanged( PT_WIDTH, "Width", FF_TYPE_STANDARD, 1.0f, 1.0f, 16.0f );
	AddRanged( PT_TRAIL, "Trail", FF_TYPE_STANDARD, 3.0f, 0.0f, 32.0f );
	AddRanged( PT_SOFTNESS, "Softness", FF_TYPE_STANDARD, 0.0f, 0.0f, 1.0f );
	AddRanged( PT_GAP, "Gap", FF_TYPE_STANDARD, 0.0f, 0.0f, 1.0f );
	AddRanged( PT_ROTATION, "Rotation", FF_TYPE_STANDARD, 0.0f, 0.0f, 360.0f );
	AddRanged( PT_CENTER_X, "Center X", FF_TYPE_STANDARD, 0.5f, 0.0f, 1.0f );
	AddRanged( PT_CENTER_Y, "Center Y", FF_TYPE_STANDARD, 0.5f, 0.0f, 1.0f );
	AddRanged( PT_OFFSET, "Offset", FF_TYPE_STANDARD, 0.0f, 0.0f, 1.0f );
	AddRanged( PT_FLOOR, "Background", FF_TYPE_STANDARD, 0.0f, 0.0f, 1.0f );

	SetParamInfo( PT_INVERT, "Invert", FF_TYPE_BOOLEAN, false );
	SetParamInfo( PT_RESTART, "Restart", FF_TYPE_EVENT, false );
	params[ PT_INVERT ]  = 0.0f;
	params[ PT_RESTART ] = 0.0f;

	SetParamGroup( PT_SPEED, "Timing" );
	SetParamGroup( PT_OFFSET, "Timing" );
	SetParamGroup( PT_SOFTNESS, "Look" );
	SetParamGroup( PT_GAP, "Look" );
	SetParamGroup( PT_FLOOR, "Look" );
	SetParamGroup( PT_ROTATION, "Position" );
	SetParamGroup( PT_CENTER_X, "Position" );
	SetParamGroup( PT_CENTER_Y, "Position" );
}

void SliceChaseFX::AddRanged( unsigned int index, const char* name, unsigned int type, float def, float mn, float mx )
{
	SetParamInfo( index, name, type, def );
	// SetParamInfo clamps STANDARD defaults to 0..1, restore the real default for ranged params
	ParamInfo* info = FindParamInfo( index );
	if( info != nullptr )
		info->defaultFloatVal = def;
	SetParamRange( index, mn, mx );
	params[ index ] = def;
}

void SliceChaseFX::AddOption( unsigned int index, const char* name, const char* const* names, unsigned int n, float def )
{
	SetOptionParamInfo( index, name, n, def );
	for( unsigned int i = 0; i < n; i++ )
		SetParamElementInfo( index, i, names[ i ], (float)i );
	params[ index ] = def;
}

FFResult SliceChaseFX::InitGL( const FFGLViewportStruct* vp )
{
	if( !shader.Compile( _vertexShaderCode, _fragmentShaderCode ) )
	{
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		DeInitGL();
		return FF_FAIL;
	}
	return CFFGLPlugin::InitGL( vp );
}

FFResult SliceChaseFX::DeInitGL()
{
	shader.FreeGLResources();
	quad.Release();
	return FF_SUCCESS;
}

void SliceChaseFX::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	if( haveBeat && newBarPhase < lastBarPhase - 0.5f )
		barCount += 1.0; // wrapped into a new bar
	lastBarPhase = newBarPhase;
	hostBpm      = newBpm;
	haveBeat     = true;
}

FFResult SliceChaseFX::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( pGL->numInputTextures < 1 )
		return FF_FAIL;
	if( pGL->inputTextures[ 0 ] == NULL )
		return FF_FAIL;

	// ---- clock
	auto now = std::chrono::steady_clock::now();
	double dt = 0.0;
	if( clockStarted )
		dt = std::chrono::duration< double >( now - lastTick ).count();
	lastTick     = now;
	clockStarted = true;
	if( dt < 0.0 ) dt = 0.0;
	if( dt > 0.1 ) dt = 0.1;

	internalBeats += dt * 2.0; // 120 BPM fallback if the host never sends beat info

	// ---- chase position in steps
	int sync = (int)( params[ PT_SYNC ] + 0.5f );
	if( sync < 0 ) sync = 0;
	if( sync >= (int)kNumSyncs ) sync = (int)kNumSyncs - 1;

	freePos += dt * (double)params[ PT_SPEED ];

	double rawPos;
	if( sync == 0 )
	{
		rawPos = freePos;
	}
	else
	{
		double beats = haveBeat ? ( barCount + (double)lastBarPhase ) * 4.0 : internalBeats;
		rawPos       = beats / kBeatsPerStep[ sync ];
	}

	if( sync != lastSync )
	{
		posShift = 0.0; // a different clock: forget the old restart anchor
		lastSync = sync;
	}
	if( restartArmed )
	{
		// shift so the current step becomes step 0 (keeps the beat grid)
		posShift     = std::floor( rawPos );
		restartArmed = false;
	}
	double pos = rawPos - posShift;
	if( pos < 0.0 )
		pos = 0.0;

	double posInt  = std::floor( pos );
	double posFrac = pos - posInt;
	posInt         = std::fmod( posInt, 8388608.0 ); // stay inside exact float integer range

	// ---- draw
	ScopedShaderBinding shaderBinding( shader.GetGLID() );
	ScopedSamplerActivation activateSampler( 0 );
	Scoped2DTextureBinding textureBinding( pGL->inputTextures[ 0 ]->Handle );

	shader.Set( "InputTexture", 0 );
	FFGLTexCoords maxCoords = GetMaxGLTexCoords( *pGL->inputTextures[ 0 ] );
	shader.Set( "MaxUV", maxCoords.s, maxCoords.t );
	shader.Set( "Resolution", (float)pGL->inputTextures[ 0 ]->Width, (float)pGL->inputTextures[ 0 ]->Height );

	shader.Set( "PosInt", (float)posInt );
	shader.Set( "PosFrac", (float)posFrac );
	shader.Set( "OffsetFrac", params[ PT_OFFSET ] );
	shader.Set( "ShapeF", params[ PT_SHAPE ] );
	shader.Set( "OrderF", params[ PT_ORDER ] );
	shader.Set( "SmoothF", params[ PT_MOTION ] );
	shader.Set( "SlicesF", params[ PT_SLICES ] );
	shader.Set( "Width", params[ PT_WIDTH ] );
	shader.Set( "Trail", params[ PT_TRAIL ] );
	shader.Set( "Softness", params[ PT_SOFTNESS ] );
	shader.Set( "Gap", params[ PT_GAP ] );
	shader.Set( "Rotation", params[ PT_ROTATION ] * 0.0174532925f );
	shader.Set( "Center", params[ PT_CENTER_X ], params[ PT_CENTER_Y ] );
	shader.Set( "FloorLevel", params[ PT_FLOOR ] );
	shader.Set( "InvertF", params[ PT_INVERT ] );

	quad.Draw();

	return FF_SUCCESS;
}

FFResult SliceChaseFX::SetFloatParameter( unsigned int index, float value )
{
	if( index >= PT_COUNT )
		return FF_FAIL;
	if( index == PT_RESTART )
	{
		if( value > 0.5f && params[ PT_RESTART ] <= 0.5f )
			restartArmed = true;
	}
	params[ index ] = value;
	return FF_SUCCESS;
}

float SliceChaseFX::GetFloatParameter( unsigned int index )
{
	if( index >= PT_COUNT )
		return 0.0f;
	return params[ index ];
}
