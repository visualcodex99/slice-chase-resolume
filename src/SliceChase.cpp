// =====================================================================================
//  CODICE Slice Chase  -  FFGL effect for Resolume Arena / Avenue 7.3.1+
//  CODICE VISUAL - David Salinas
//
//  Chases YOUR Advanced Output slices (read from the saved .xml) or a generated pattern,
//  BPM synced, with trail (decay) per slice.
//  Shapes (= order of the chase): Horizontal, Vertical, Diagonal, Radial, Sweep, Spiral,
//          Center Out H/V, Box, Diamond, Grid, Hex Cells, Hex Rings, List Order
//  Orders: Forward, Reverse, Ping-Pong, Random, Shuffle
//
//  The GitHub workflow drops this file (+ SliceParser.h) into the FFGL SDK and builds it.
// =====================================================================================
#include <FFGLSDK.h>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
// =====================================================================================
//  SliceParser.h - reads Resolume Arena Advanced Output XML (screen setup / preset)
//  and turns the slices into polygons in composition pixels (y down), plus an ID map.
//  No dependencies, header only, C++11.
// =====================================================================================
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <cmath>
#include <algorithm>

#include <sys/types.h>
#include <sys/stat.h>

namespace codice
{

struct SliceShape
{
	std::string name;
	std::string type;      // Slice, Polygon, ...
	bool enabled = true;
	std::vector< float > pts; // x0,y0,x1,y1,... composition pixels, y down
	float cx = 0.f, cy = 0.f; // centroid (bbox center)
	float area = 0.f;         // bbox area
};

struct SliceSet
{
	float compW = 1920.f;
	float compH = 1080.f;
	std::vector< SliceShape > shapes;
};

// ---------------------------------------------------------------- file helpers
#ifdef _WIN32
// UTF-8 -> UTF-16 without the Win32 NLS API (FFGL compiles windows.h with NONLS)
inline std::wstring Utf8ToWide( const std::string& s )
{
	std::wstring w;
	size_t i = 0;
	while( i < s.size() )
	{
		unsigned char c = (unsigned char)s[ i ];
		unsigned int cp = 0;
		int extra       = 0;
		if( c < 0x80 ) { cp = c; extra = 0; }
		else if( ( c >> 5 ) == 0x6 ) { cp = c & 0x1F; extra = 1; }
		else if( ( c >> 4 ) == 0xE ) { cp = c & 0x0F; extra = 2; }
		else if( ( c >> 3 ) == 0x1E ) { cp = c & 0x07; extra = 3; }
		else { cp = c; extra = 0; } // not UTF-8: treat as Latin-1
		i++;
		for( int k = 0; k < extra && i < s.size(); k++, i++ )
			cp = ( cp << 6 ) | ( (unsigned char)s[ i ] & 0x3F );
		if( cp >= 0x10000 )
		{
			cp -= 0x10000;
			w += (wchar_t)( 0xD800 + ( cp >> 10 ) );
			w += (wchar_t)( 0xDC00 + ( cp & 0x3FF ) );
		}
		else
			w += (wchar_t)cp;
	}
	return w;
}
#endif

inline bool ReadWholeFile( const std::string& utf8Path, std::string& out )
{
	FILE* f = nullptr;
#ifdef _WIN32
	f = _wfopen( Utf8ToWide( utf8Path ).c_str(), L"rb" );
	if( !f )
		f = fopen( utf8Path.c_str(), "rb" ); // fall back to ANSI code page
#else
	f = fopen( utf8Path.c_str(), "rb" );
#endif
	if( !f )
		return false;
	out.clear();
	char buf[ 65536 ];
	size_t r;
	while( ( r = fread( buf, 1, sizeof( buf ), f ) ) > 0 )
		out.append( buf, r );
	fclose( f );
	return true;
}

inline long long FileStamp( const std::string& utf8Path )
{
#ifdef _WIN32
	struct _stat64 st;
	if( _wstat64( Utf8ToWide( utf8Path ).c_str(), &st ) != 0 )
		return -1;
	return (long long)st.st_mtime * 1000LL + (long long)( st.st_size % 1000 );
#else
	struct stat st;
	if( stat( utf8Path.c_str(), &st ) != 0 )
		return -1;
	return (long long)st.st_mtime * 1000LL + (long long)( st.st_size % 1000 );
#endif
}

// ---------------------------------------------------------------- tiny XML scanner
inline std::string XmlAttr( const std::string& tag, const char* key )
{
	std::string k = std::string( " " ) + key + "=\"";
	size_t p      = tag.find( k );
	if( p == std::string::npos )
		return std::string();
	p += k.size();
	size_t e = tag.find( '"', p );
	if( e == std::string::npos )
		return std::string();
	std::string v = tag.substr( p, e - p );
	// decode the common entities
	std::string o;
	o.reserve( v.size() );
	for( size_t i = 0; i < v.size(); i++ )
	{
		if( v[ i ] == '&' )
		{
			if( v.compare( i, 5, "&amp;" ) == 0 ) { o += '&'; i += 4; continue; }
			if( v.compare( i, 4, "&lt;" ) == 0 ) { o += '<'; i += 3; continue; }
			if( v.compare( i, 4, "&gt;" ) == 0 ) { o += '>'; i += 3; continue; }
			if( v.compare( i, 6, "&quot;" ) == 0 ) { o += '"'; i += 5; continue; }
			if( v.compare( i, 6, "&apos;" ) == 0 ) { o += '\''; i += 5; continue; }
		}
		o += v[ i ];
	}
	return o;
}

inline std::string XmlTagName( const std::string& tag ) // tag content without < >
{
	size_t s = ( !tag.empty() && tag[ 0 ] == '/' ) ? 1 : 0;
	size_t e = s;
	while( e < tag.size() && !isspace( (unsigned char)tag[ e ] ) && tag[ e ] != '/' && tag[ e ] != '>' )
		e++;
	return tag.substr( s, e - s );
}

inline void FinishShape( SliceShape& sh, std::vector< float >& rect, std::vector< float >& contour )
{
	sh.pts = contour.size() >= 6 ? contour : rect;
	if( sh.pts.size() >= 6 )
	{
		float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
		for( size_t i = 0; i + 1 < sh.pts.size(); i += 2 )
		{
			x0 = std::min( x0, sh.pts[ i ] );
			x1 = std::max( x1, sh.pts[ i ] );
			y0 = std::min( y0, sh.pts[ i + 1 ] );
			y1 = std::max( y1, sh.pts[ i + 1 ] );
		}
		sh.cx   = 0.5f * ( x0 + x1 );
		sh.cy   = 0.5f * ( y0 + y1 );
		sh.area = ( x1 - x0 ) * ( y1 - y0 );
	}
}

// Parses every slice / polygon in every screen. Output masks are ignored.
inline bool ParseAdvancedOutput( const std::string& xml, SliceSet& out )
{
	out.shapes.clear();
	bool inLayers = false;
	int depth     = 0; // depth inside <layers>
	bool inShape  = false;
	int section   = 0; // 1 = InputRect, 2 = InputContour
	bool gotName = false, gotEnabled = false;
	SliceShape cur;
	std::vector< float > rect, contour;

	size_t pos = 0;
	while( true )
	{
		size_t a = xml.find( '<', pos );
		if( a == std::string::npos )
			break;
		size_t b = xml.find( '>', a );
		if( b == std::string::npos )
			break;
		pos = b + 1;
		if( xml.compare( a, 4, "<!--" ) == 0 )
		{
			size_t c = xml.find( "-->", a );
			if( c == std::string::npos )
				break;
			pos = c + 3;
			continue;
		}
		if( xml[ a + 1 ] == '?' || xml[ a + 1 ] == '!' )
			continue;

		std::string tag   = xml.substr( a + 1, b - a - 1 );
		bool closing      = !tag.empty() && tag[ 0 ] == '/';
		bool selfClosing  = !tag.empty() && tag[ tag.size() - 1 ] == '/';
		std::string name  = XmlTagName( tag );

		if( name == "CurrentCompositionTextureSize" && !closing )
		{
			float w = (float)atof( XmlAttr( tag, "width" ).c_str() );
			float h = (float)atof( XmlAttr( tag, "height" ).c_str() );
			if( w > 0.f && h > 0.f )
			{
				out.compW = w;
				out.compH = h;
			}
			continue;
		}

		if( !inLayers )
		{
			if( name == "layers" && !closing && !selfClosing )
			{
				inLayers = true;
				depth    = 0;
			}
			continue;
		}

		// ---- inside <layers>
		if( closing )
		{
			if( depth == 0 && name == "layers" )
			{
				inLayers = false;
				continue;
			}
			depth--;
			if( inShape && depth == 0 )
			{
				FinishShape( cur, rect, contour );
				if( cur.pts.size() >= 6 && cur.type.find( "Mask" ) == std::string::npos )
					out.shapes.push_back( cur );
				inShape = false;
			}
			if( name == "InputRect" || name == "InputContour" )
				section = 0;
			continue;
		}

		if( depth == 0 && !selfClosing )
		{
			// a new layer element (Slice, Polygon, ...)
			inShape = true;
			cur     = SliceShape();
			cur.type = name;
			rect.clear();
			contour.clear();
			gotName = gotEnabled = false;
			section = 0;
		}

		if( inShape )
		{
			if( name == "Param" )
			{
				std::string pn = XmlAttr( tag, "name" );
				if( pn == "Name" && !gotName )
				{
					cur.name = XmlAttr( tag, "value" );
					gotName  = true;
				}
				else if( pn == "Enabled" && !gotEnabled )
				{
					cur.enabled = XmlAttr( tag, "value" ) != "0";
					gotEnabled  = true;
				}
			}
			else if( name == "InputRect" && !selfClosing )
				section = 1;
			else if( name == "InputContour" && !selfClosing )
				section = 2;
			else if( name == "v" && section != 0 )
			{
				float x = (float)atof( XmlAttr( tag, "x" ).c_str() );
				float y = (float)atof( XmlAttr( tag, "y" ).c_str() );
				std::vector< float >& dst = section == 1 ? rect : contour;
				dst.push_back( x );
				dst.push_back( y );
			}
		}

		if( !selfClosing )
			depth++;
	}
	return !out.shapes.empty();
}

// ---------------------------------------------------------------- name helpers
inline std::string Upper( std::string s )
{
	for( size_t i = 0; i < s.size(); i++ )
		s[ i ] = (char)toupper( (unsigned char)s[ i ] );
	return s;
}
inline std::string Trim( const std::string& s )
{
	size_t a = 0, b = s.size();
	while( a < b && isspace( (unsigned char)s[ a ] ) ) a++;
	while( b > a && isspace( (unsigned char)s[ b - 1 ] ) ) b--;
	return s.substr( a, b - a );
}

// "CORAL PATA L" -> "CORAL PATA", "OJO_R" -> "OJO". Anything else unchanged.
inline std::string PairKey( const std::string& name )
{
	std::string u = Trim( Upper( name ) );
	if( u.size() >= 3 )
	{
		char last = u[ u.size() - 1 ];
		char sep  = u[ u.size() - 2 ];
		if( ( last == 'L' || last == 'R' ) && ( sep == ' ' || sep == '_' || sep == '-' ) )
			return Trim( u.substr( 0, u.size() - 2 ) );
	}
	return u;
}

// Filter syntax: comma separated words. "CORAL, OJO" keeps names containing CORAL or OJO.
// "-PATA" excludes names containing PATA. Empty = everything.
inline bool PassesFilter( const std::string& name, const std::string& filter )
{
	std::string n = Upper( name );
	std::vector< std::string > inc, exc;
	size_t s = 0;
	while( s <= filter.size() )
	{
		size_t e = filter.find( ',', s );
		if( e == std::string::npos )
			e = filter.size();
		std::string w = Trim( Upper( filter.substr( s, e - s ) ) );
		if( !w.empty() )
		{
			if( w[ 0 ] == '-' )
			{
				w = Trim( w.substr( 1 ) );
				if( !w.empty() )
					exc.push_back( w );
			}
			else
				inc.push_back( w );
		}
		s = e + 1;
	}
	for( size_t i = 0; i < exc.size(); i++ )
		if( n.find( exc[ i ] ) != std::string::npos )
			return false;
	if( inc.empty() )
		return true;
	for( size_t i = 0; i < inc.size(); i++ )
		if( n.find( inc[ i ] ) != std::string::npos )
			return true;
	return false;
}

// ---------------------------------------------------------------- rasterizer
// Fills idMap (w*h, row 0 = TOP of the composition) with shapeIndex+1, 0 = no slice.
// Only shapes with include[i] == true are drawn; later shapes win on overlap.
inline void RasterizeIds( const SliceSet& set, const std::vector< bool >& include, int w, int h,
                          std::vector< float >& idMap )
{
	idMap.assign( (size_t)w * (size_t)h, 0.f );
	float sx = (float)w / set.compW;
	float sy = (float)h / set.compH;
	std::vector< float > xs;
	for( size_t si = 0; si < set.shapes.size(); si++ )
	{
		if( si >= include.size() || !include[ si ] )
			continue;
		const std::vector< float >& p = set.shapes[ si ].pts;
		size_t n = p.size() / 2;
		if( n < 3 )
			continue;
		float y0 = 1e30f, y1 = -1e30f;
		for( size_t i = 0; i < n; i++ )
		{
			y0 = std::min( y0, p[ i * 2 + 1 ] * sy );
			y1 = std::max( y1, p[ i * 2 + 1 ] * sy );
		}
		int r0 = std::max( 0, (int)std::floor( y0 ) );
		int r1 = std::min( h - 1, (int)std::ceil( y1 ) );
		float idv = (float)( si + 1 );
		for( int r = r0; r <= r1; r++ )
		{
			float yc = (float)r + 0.5f;
			xs.clear();
			for( size_t i = 0; i < n; i++ )
			{
				size_t j  = ( i + 1 ) % n;
				float ax = p[ i * 2 ] * sx, ay = p[ i * 2 + 1 ] * sy;
				float bx = p[ j * 2 ] * sx, by = p[ j * 2 + 1 ] * sy;
				if( ( ay <= yc && by > yc ) || ( by <= yc && ay > yc ) )
					xs.push_back( ax + ( yc - ay ) / ( by - ay ) * ( bx - ax ) );
			}
			std::sort( xs.begin(), xs.end() );
			float* row = &idMap[ (size_t)r * (size_t)w ];
			for( size_t k = 0; k + 1 < xs.size(); k += 2 )
			{
				int c0 = std::max( 0, (int)std::ceil( xs[ k ] - 0.5f ) );
				int c1 = std::min( w - 1, (int)std::floor( xs[ k + 1 ] - 0.5f ) );
				for( int c = c0; c <= c1; c++ )
					row[ c ] = idv;
			}
		}
	}
}

}//namespace codice


using namespace ffglex;

static const int kMaxSlices = 256;

// ---------------------------------------------------------------- parameters
enum ParamIndex : FFUInt32
{
	PT_SOURCE = 0,
	PT_FILE,
	PT_PATH,
	PT_FILTER,
	PT_LINK,
	PT_MERGE,
	PT_SKIPFULL,
	PT_RELOAD,
	PT_SHAPE,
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
	"Center Out V", "Box", "Diamond", "Grid", "Hex Cells", "Hex Rings", "List Order"
};
static const unsigned int kNumShapes = sizeof( kShapeNames ) / sizeof( kShapeNames[ 0 ] );
static const int kShapeListOrder     = 13;

static const char* kSourceNames[] = { "My Slices", "Pattern" };
static const char* kLinkNames[]   = { "Auto", "On", "Off" };
static const unsigned int kNumLinks = 3;
static const unsigned int kNumSources = 2;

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
uniform float SliceMode;   // 1 = chase the slices loaded from the Advanced Output file
uniform sampler2D SliceTex; // slice id map (id+1, 0 = none)
uniform float SliceCount;  // number of chase steps (groups) in slice mode
uniform float Rank[ 256 ];  // slice id -> chase position, -1 = not chased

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
	bool outside = false;
	if( SliceMode > 0.5 )
	{
		// ---------- your Advanced Output slices: id map + rank table from the CPU
		int id = int( texture( SliceTex, uvn ).r + 0.5 ) - 1;
		c      = 0.0;
		edge   = 0.5;
		cont   = false;
		count  = max( int( SliceCount + 0.5 ), 1 );
		if( id < 0 || id >= 256 )
		{
			outside = true;
			idx     = -1;
		}
		else
		{
			idx = int( Rank[ id ] + 0.5 );
			if( idx < 0 ) outside = true;
		}
	}
	else
	{
		evalShape( shape, uvn, aspect, N, c, idx, count, edge, cont );
	}
	count = max( count, 1 );

	// position (integer + fraction kept apart for precision over long shows)
	float offs = OffsetFrac * float( count );
	float pf   = PosFrac + offs;
	int   T    = int( PosInt ) + int( floor( pf ) );
	float fr   = fract( pf );

	float lit      = 0.0;
	float edgeMask = 1.0;

	if( outside )
	{
		lit = 0.0; // not part of any chased slice: Background level only
	}
	else if( SmoothF > 0.5 && cont && order <= 2 )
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
	if( outside ) m = FloorLevel;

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
	FFResult SetTextParameter( unsigned int index, const char* value ) override;
	char* GetTextParameter( unsigned int index ) override;
	void SetBeatInfo( float bpm, float barPhase ) override;

private:
	void AddRanged( unsigned int index, const char* name, unsigned int type, float def, float mn, float mx );
	void AddOption( unsigned int index, const char* name, const char* const* names, unsigned int n, float def );

	std::string EffectivePath() const;
	void LoadSlices();
	void RebuildIncluded();
	void UploadIdMap();
	void RebuildOrder();
	void SetStatus( const std::string& s );

	FFGLShader shader;
	FFGLScreenQuad quad;

	float params[ PT_COUNT ];
	std::string fileParam, pathParam, filterParam;

	// beat tracking
	bool haveBeat        = false;
	float lastBarPhase   = 0.0f;
	double barCount      = 0.0;
	double internalBeats = 0.0;

	// running position
	double freePos    = 0.0;
	double posShift   = 0.0;
	bool restartArmed = false;
	int lastSync      = -1;

	bool clockStarted = false;
	std::chrono::steady_clock::time_point lastTick;

	// slices from the Advanced Output file
	codice::SliceSet slices;
	bool slicesLoaded   = false;
	bool needLoad       = true;
	bool needIncluded   = true;
	bool needOrder      = true;
	std::string loadedPath;
	long long loadedStamp = -1;
	double stampTimer     = 0.0;
	std::vector< bool > included;
	std::vector< float > rankTable;
	int sliceSteps = 1;
	std::vector< float > orderSig;
	GLuint idTex   = 0;
	bool idDirty   = true;
	std::string status;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< SliceChaseFX >,
	"CVSC",                         // unique ID (4 chars)
	"CODICE Slice Chase",           // name shown in Resolume
	2,                              // API major
	1,                              // API minor
	1,                              // plugin major
	1,                              // plugin minor
	FF_EFFECT,
	"BPM synced chase over your Advanced Output slices, with presets and trail",
	"CODICE VISUAL - David Salinas"
);

SliceChaseFX::SliceChaseFX()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	for( unsigned int i = 0; i < PT_COUNT; i++ )
		params[ i ] = 0.0f;
	rankTable.assign( kMaxSlices, -1.0f );

	// ---- slices
	AddOption( PT_SOURCE, "Source", kSourceNames, kNumSources, 0.0f );
	SetFileParamInfo( PT_FILE, "Slices File", { "xml" }, "" );
	SetParamInfo( PT_PATH, "Slices Path", FF_TYPE_TEXT, "" );
	SetParamInfo( PT_FILTER, "Filter", FF_TYPE_TEXT, "" );
	AddOption( PT_LINK, "Link L/R", kLinkNames, kNumLinks, 0.0f );
	AddRanged( PT_MERGE, "Merge", FF_TYPE_STANDARD, 0.02f, 0.0f, 0.25f );
	SetParamInfo( PT_SKIPFULL, "Skip Full Frame", FF_TYPE_BOOLEAN, true );
	params[ PT_SKIPFULL ] = 1.0f;
	SetParamInfo( PT_RELOAD, "Reload", FF_TYPE_EVENT, false );

	// ---- chase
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

	SetParamGroup( PT_FILE, "My Slices" );
	SetParamGroup( PT_PATH, "My Slices" );
	SetParamGroup( PT_FILTER, "My Slices" );
	SetParamGroup( PT_LINK, "My Slices" );
	SetParamGroup( PT_MERGE, "My Slices" );
	SetParamGroup( PT_SKIPFULL, "My Slices" );
	SetParamGroup( PT_RELOAD, "My Slices" );
	SetParamGroup( PT_SLICES, "Pattern" );
	SetParamGroup( PT_MOTION, "Pattern" );
	SetParamGroup( PT_SOFTNESS, "Pattern" );
	SetParamGroup( PT_GAP, "Pattern" );
	SetParamGroup( PT_SPEED, "Timing" );
	SetParamGroup( PT_OFFSET, "Timing" );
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
	idDirty = true;
	return CFFGLPlugin::InitGL( vp );
}

FFResult SliceChaseFX::DeInitGL()
{
	shader.FreeGLResources();
	quad.Release();
	if( idTex != 0 )
	{
		glDeleteTextures( 1, &idTex );
		idTex = 0;
	}
	idDirty = true;
	return FF_SUCCESS;
}

void SliceChaseFX::SetBeatInfo( float newBpm, float newBarPhase )
{
	CFFGLPlugin::SetBeatInfo( newBpm, newBarPhase );
	if( haveBeat && newBarPhase < lastBarPhase - 0.5f )
		barCount += 1.0; // wrapped into a new bar
	lastBarPhase = newBarPhase;
	haveBeat     = true;
}

// ---------------------------------------------------------------- slices
void SliceChaseFX::SetStatus( const std::string& s )
{
	if( s == status )
		return;
	status = s;
	SetParamDisplayName( PT_SOURCE, s, true );
}

std::string SliceChaseFX::EffectivePath() const
{
	std::string p = codice::Trim( fileParam );
	if( p.empty() )
		p = codice::Trim( pathParam );
	if( p.size() >= 2 && p[ 0 ] == '"' && p[ p.size() - 1 ] == '"' )
		p = p.substr( 1, p.size() - 2 );
	return p;
}

void SliceChaseFX::LoadSlices()
{
	needLoad     = false;
	slicesLoaded = false;
	slices.shapes.clear();
	loadedPath  = EffectivePath();
	loadedStamp = -1;
	if( loadedPath.empty() )
	{
		SetStatus( "Source (no slices file)" );
	}
	else
	{
		std::string xml;
		if( !codice::ReadWholeFile( loadedPath, xml ) )
			SetStatus( "Source (file not found)" );
		else if( !codice::ParseAdvancedOutput( xml, slices ) )
			SetStatus( "Source (no slices in file)" );
		else
		{
			slicesLoaded = true;
			loadedStamp  = codice::FileStamp( loadedPath );
		}
	}
	needIncluded = true;
}

void SliceChaseFX::RebuildIncluded()
{
	needIncluded = false;
	included.assign( slices.shapes.size(), false );
	float full = 0.9f * slices.compW * slices.compH;
	int n      = 0;
	for( size_t i = 0; i < slices.shapes.size() && (int)i < kMaxSlices; i++ )
	{
		const codice::SliceShape& s = slices.shapes[ i ];
		if( !s.enabled )
			continue;
		if( params[ PT_SKIPFULL ] > 0.5f && s.area >= full )
			continue;
		if( !codice::PassesFilter( s.name, filterParam ) )
			continue;
		included[ i ] = true;
		n++;
	}
	if( slicesLoaded )
		SetStatus( "Source (" + std::to_string( n ) + " slices)" );
	idDirty   = true;
	needOrder = true;
}

void SliceChaseFX::UploadIdMap()
{
	idDirty = false;
	if( !slicesLoaded )
		return;
	float scale = std::min( 1.0f, 2048.0f / std::max( slices.compW, slices.compH ) );
	int w       = std::max( 1, (int)std::lround( slices.compW * scale ) );
	int h       = std::max( 1, (int)std::lround( slices.compH * scale ) );

	std::vector< float > ids;
	codice::RasterizeIds( slices, included, w, h, ids );
	// GL rows start at the bottom
	std::vector< float > flipped( ids.size() );
	for( int r = 0; r < h; r++ )
		std::copy( ids.begin() + (size_t)r * w, ids.begin() + (size_t)( r + 1 ) * w,
		           flipped.begin() + (size_t)( h - 1 - r ) * w );

	if( idTex == 0 )
		glGenTextures( 1, &idTex );
	Scoped2DTextureBinding bind( idTex );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_R32F, w, h, 0, GL_RED, GL_FLOAT, flipped.data() );
}

static void Rot( float& x, float& y, float a )
{
	float s = std::sin( a ), c = std::cos( a );
	float nx = c * x - s * y;
	float ny = s * x + c * y;
	x = nx;
	y = ny;
}

// Gives every chased slice its position in the chase (groups L/R pairs, merges ties).
void SliceChaseFX::RebuildOrder()
{
	needOrder = false;
	rankTable.assign( kMaxSlices, -1.0f );
	sliceSteps = 1;
	if( !slicesLoaded )
		return;

	struct Group
	{
		std::string key;
		float sum = 0.f;
		int n = 0, first = 1 << 30;
		std::vector< int > members;
		float order = 0.f;
	};
	const float TAU = 6.28318530718f;
	int shape    = (int)( params[ PT_SHAPE ] + 0.5f );
	float aspect = slices.compW / std::max( slices.compH, 1.0f );
	float rotA   = params[ PT_ROTATION ] * 0.0174532925f;
	float Cx = params[ PT_CENTER_X ], Cy = params[ PT_CENTER_Y ];
	float maxR = 1e-4f;
	{
		float xs[ 2 ] = { 0.f, 1.f };
		for( int a = 0; a < 2; a++ )
			for( int b = 0; b < 2; b++ )
				maxR = std::max( maxR, std::hypot( ( xs[ a ] - Cx ) * aspect, xs[ b ] - Cy ) );
	}

	// Link L/R: Auto = only for shapes that are symmetric left/right
	int linkMode = (int)( params[ PT_LINK ] + 0.5f );
	bool link    = linkMode == 1;
	if( linkMode == 0 )
		link = !( shape == 0 || shape == 2 || shape == 4 || shape == 5 );

	std::vector< Group > groups;
	for( size_t i = 0; i < slices.shapes.size() && (int)i < kMaxSlices; i++ )
	{
		if( i >= included.size() || !included[ i ] )
			continue;
		const codice::SliceShape& s = slices.shapes[ i ];

		// position of this slice along the chase
		float ux  = s.cx / slices.compW;          // 0..1 left -> right
		float uy  = 1.0f - s.cy / slices.compH;   // 0..1 bottom -> top
		float pcx = ( ux - 0.5f ) * aspect, pcy = uy - 0.5f; // screen centered
		float pkx = ( ux - Cx ) * aspect, pky = uy - Cy;     // around Center X/Y
		float key = 0.f;
		if( shape <= 2 || shape == 6 || shape == 7 )
		{
			float dx = 1.f, dy = 0.f;
			if( shape == 1 || shape == 7 ) { dx = 0.f; dy = -1.f; }
			if( shape == 2 ) { dx = 0.70710678f; dy = -0.70710678f; }
			Rot( dx, dy, -rotA );
			float d = pcx * dx + pcy * dy;
			key     = ( shape == 6 || shape == 7 ) ? std::fabs( d ) : d;
		}
		else if( shape == 3 )
			key = std::hypot( pkx, pky ) / maxR;
		else if( shape == 4 || shape == 5 )
		{
			float qx = pkx, qy = pky;
			Rot( qx, qy, rotA );
			float a = 0.25f - std::atan2( qy, qx ) / TAU;
			a -= std::floor( a );
			if( shape == 5 )
			{
				a += 1.5f * std::hypot( pkx, pky ) / maxR;
				a -= std::floor( a );
			}
			key = a;
		}
		else if( shape == 8 || shape == 9 )
		{
			float qx = pkx, qy = pky;
			Rot( qx, qy, rotA );
			float mx = std::max( std::max( Cx, 1.f - Cx ) * aspect, 1e-4f );
			float my = std::max( std::max( Cy, 1.f - Cy ), 1e-4f );
			key = ( shape == 8 ) ? std::max( std::fabs( qx ) / mx, std::fabs( qy ) / my )
			                     : 0.5f * ( std::fabs( qx ) / mx + std::fabs( qy ) / my );
		}
		else
			key = (float)i; // Grid / Hex / List Order: order of the Advanced Output list

		std::string gkey = link ? codice::PairKey( s.name ) : ( "#" + std::to_string( i ) );
		size_t g = 0;
		for( ; g < groups.size(); g++ )
			if( groups[ g ].key == gkey )
				break;
		if( g == groups.size() )
		{
			groups.push_back( Group() );
			groups.back().key = gkey;
		}
		Group& gr = groups[ g ];
		gr.sum += key;
		gr.n++;
		gr.first = std::min( gr.first, (int)i );
		gr.members.push_back( (int)i );
	}
	if( groups.empty() )
		return;
	for( size_t g = 0; g < groups.size(); g++ )
		groups[ g ].order = ( shape <= 9 ) ? groups[ g ].sum / (float)groups[ g ].n : (float)groups[ g ].first;

	std::vector< int > idx( groups.size() );
	for( size_t i = 0; i < idx.size(); i++ )
		idx[ i ] = (int)i;
	std::stable_sort( idx.begin(), idx.end(), [ & ]( int a, int b ) {
		if( groups[ a ].order != groups[ b ].order )
			return groups[ a ].order < groups[ b ].order;
		return groups[ a ].first < groups[ b ].first;
	} );

	float kmin = groups[ idx.front() ].order, kmax = groups[ idx.back() ].order;
	bool listOrder = !( shape <= 9 );
	float tol      = listOrder ? 0.0f : params[ PT_MERGE ] * ( kmax - kmin );

	int rank    = 0;
	float start = groups[ idx[ 0 ] ].order;
	for( size_t k = 0; k < idx.size(); k++ )
	{
		Group& gr = groups[ idx[ k ] ];
		if( k > 0 && gr.order - start > tol )
		{
			rank++;
			start = gr.order;
		}
		for( size_t m = 0; m < gr.members.size(); m++ )
			rankTable[ gr.members[ m ] ] = (float)rank;
	}
	sliceSteps = rank + 1;
}

// ---------------------------------------------------------------- render
FFResult SliceChaseFX::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	if( pGL->numInputTextures < 1 )
		return FF_FAIL;
	if( pGL->inputTextures[ 0 ] == NULL )
		return FF_FAIL;

	// ---- clock
	auto now  = std::chrono::steady_clock::now();
	double dt = 0.0;
	if( clockStarted )
		dt = std::chrono::duration< double >( now - lastTick ).count();
	lastTick     = now;
	clockStarted = true;
	if( dt < 0.0 ) dt = 0.0;
	if( dt > 0.1 ) dt = 0.1;

	internalBeats += dt * 2.0; // 120 BPM fallback if the host never sends beat info

	// ---- slices file: load / watch for changes every 2 seconds
	if( !needLoad && EffectivePath() != loadedPath )
		needLoad = true;
	stampTimer += dt;
	if( !needLoad && slicesLoaded && stampTimer > 2.0 )
	{
		stampTimer = 0.0;
		long long st = codice::FileStamp( loadedPath );
		if( st != -1 && st != loadedStamp )
			needLoad = true;
	}
	if( needLoad )
		LoadSlices();
	if( needIncluded )
		RebuildIncluded();

	std::vector< float > sig = { params[ PT_SHAPE ], params[ PT_ROTATION ], params[ PT_CENTER_X ],
	                             params[ PT_CENTER_Y ], params[ PT_MERGE ], params[ PT_LINK ] };
	if( sig != orderSig )
	{
		orderSig  = sig;
		needOrder = true;
	}
	if( needOrder )
		RebuildOrder();
	if( idDirty )
		UploadIdMap();

	bool useSlices = slicesLoaded && params[ PT_SOURCE ] < 0.5f && idTex != 0;

	// ---- chase position in steps
	int sync = (int)( params[ PT_SYNC ] + 0.5f );
	if( sync < 0 ) sync = 0;
	if( sync >= (int)kNumSyncs ) sync = (int)kNumSyncs - 1;

	freePos += dt * (double)params[ PT_SPEED ];

	double rawPos;
	if( sync == 0 )
		rawPos = freePos;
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
		posShift     = std::floor( rawPos ); // current step becomes step 0, beat grid kept
		restartArmed = false;
	}
	double pos = rawPos - posShift;
	if( pos < 0.0 )
		pos = 0.0;

	double posInt  = std::floor( pos );
	double posFrac = pos - posInt;
	posInt         = std::fmod( posInt, 8388608.0 ); // stay inside exact float integer range

	int shape = (int)( params[ PT_SHAPE ] + 0.5f );
	if( !useSlices && shape == kShapeListOrder )
		shape = 0;

	// ---- draw
	ScopedShaderBinding shaderBinding( shader.GetGLID() );

	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, useSlices ? idTex : 0 );
	glActiveTexture( GL_TEXTURE0 );

	ScopedSamplerActivation activateSampler( 0 );
	Scoped2DTextureBinding textureBinding( pGL->inputTextures[ 0 ]->Handle );

	shader.Set( "InputTexture", 0 );
	shader.Set( "SliceTex", 1 );
	FFGLTexCoords maxCoords = GetMaxGLTexCoords( *pGL->inputTextures[ 0 ] );
	shader.Set( "MaxUV", maxCoords.s, maxCoords.t );
	shader.Set( "Resolution", (float)pGL->inputTextures[ 0 ]->Width, (float)pGL->inputTextures[ 0 ]->Height );

	shader.Set( "PosInt", (float)posInt );
	shader.Set( "PosFrac", (float)posFrac );
	shader.Set( "OffsetFrac", params[ PT_OFFSET ] );
	shader.Set( "ShapeF", (float)shape );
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
	shader.Set( "SliceMode", useSlices ? 1.0f : 0.0f );
	shader.Set( "SliceCount", (float)sliceSteps );
	glUniform1fv( shader.FindUniform( "Rank" ), kMaxSlices, rankTable.data() );

	quad.Draw();

	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

// ---------------------------------------------------------------- parameters
FFResult SliceChaseFX::SetFloatParameter( unsigned int index, float value )
{
	if( index >= PT_COUNT )
		return FF_FAIL;
	if( index == PT_RESTART && value > 0.5f && params[ PT_RESTART ] <= 0.5f )
		restartArmed = true;
	if( index == PT_RELOAD && value > 0.5f && params[ PT_RELOAD ] <= 0.5f )
		needLoad = true;
	if( index == PT_SKIPFULL && value != params[ index ] )
		needIncluded = true;
	params[ index ] = value;
	return FF_SUCCESS;
}

float SliceChaseFX::GetFloatParameter( unsigned int index )
{
	if( index >= PT_COUNT )
		return 0.0f;
	return params[ index ];
}

FFResult SliceChaseFX::SetTextParameter( unsigned int index, const char* value )
{
	std::string v = value ? value : "";
	switch( index )
	{
	case PT_FILE:
		fileParam = v;
		return FF_SUCCESS;
	case PT_PATH:
		pathParam = v;
		return FF_SUCCESS;
	case PT_FILTER:
		if( v != filterParam )
		{
			filterParam  = v;
			needIncluded = true;
		}
		return FF_SUCCESS;
	}
	return FF_FAIL;
}

char* SliceChaseFX::GetTextParameter( unsigned int index )
{
	switch( index )
	{
	case PT_FILE:
		return const_cast< char* >( fileParam.c_str() );
	case PT_PATH:
		return const_cast< char* >( pathParam.c_str() );
	case PT_FILTER:
		return const_cast< char* >( filterParam.c_str() );
	}
	return (char*)FF_FAIL;
}
