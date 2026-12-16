// =====================================================================================
//  CODICE Photo Carousel  -  FFGL source for Resolume Arena / Avenue 7.3.1+
//  CODICE VISUAL - David Salinas
//
//  Pick ANY photo: the plugin loads every JPG / PNG / BMP in that folder and keeps
//  them moving in one of four layouts: Strip, Multi Strip, Columns, Mosaic.
//  Transparent background, premultiplied output.
//
//  Photos are decoded and scaled down on background threads; the render thread only
//  uploads one finished photo per frame, so loading never freezes the output.
// =====================================================================================
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

// FFGL.h includes windows.h with NONLS, which hides MultiByteToWideChar. Get it first.
#if defined( _WIN32 )
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include <FFGLSDK.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#if defined( _MSC_VER )
#pragma warning( push, 0 )
#pragma warning( disable : 4505 )
#endif
#include "stb_image.h"
#if defined( _MSC_VER )
#pragma warning( pop )
#endif

using namespace ffglex;

// ---------------------------------------------------------------- limits
static const int kMaxPhotos          = 300;
static const int kMaxSide            = 2048;                  // longest side kept in VRAM
static const int kMinSide            = 512;
static const double kVramBudget      = 700.0 * 1024 * 1024;   // all photos of a folder, before mipmaps
static const long long kPendingBytes = 600LL * 1024 * 1024;   // decoded photos waiting in RAM
static const int kMaxLines           = 8;
static const int kTorus              = 16;                    // mosaic pattern: kTorus x kTorus cells

// ---------------------------------------------------------------- parameters
enum ParamID : unsigned int
{
	PT_FILE,
	PT_RELOAD,
	PT_ORDER,
	PT_SHUFFLE,

	PT_LAYOUT,
	PT_AXIS,
	PT_ROWS,
	PT_COLUMNS,
	PT_BIG,
	PT_FIT,
	PT_FORMAT,
	PT_FOCUS,
	PT_SIZE,
	PT_GAP,
	PT_ZOOM,
	PT_TILT,

	PT_SPEED,
	PT_DIRECTION,
	PT_ALTERNATE,
	PT_VARIATION,

	PT_RADIUS,
	PT_BORDER,
	PT_RED,
	PT_GREEN,
	PT_BLUE,
	PT_SHADOW,
	PT_EDGE,

	PT_COUNT
};

enum { LAYOUT_STRIP, LAYOUT_MULTI, LAYOUT_COLUMNS, LAYOUT_MOSAIC };
enum { FIT_AUTO, FIT_FULL, FIT_CROP };

static const char* const kOrderNames[]     = { "By Name", "Random" };
static const char* const kLayoutNames[]    = { "Strip", "Multi Strip", "Columns", "Mosaic" };
static const char* const kAxisNames[]      = { "Horizontal", "Vertical" };
static const char* const kFitNames[]       = { "Auto", "Full Photo", "Crop" };
static const char* const kFormatNames[]    = { "16:9", "3:2", "1:1", "4:5", "9:16" };
static const float kFormatAspect[]         = { 16.f / 9.f, 1.5f, 1.f, 0.8f, 9.f / 16.f };
static const char* const kDirectionNames[] = { "Left / Up", "Right / Down" };

// ---------------------------------------------------------------- shaders
static const char _vertexShaderCode[] = R"(#version 410 core
uniform vec4 uRect;   // centre xy, half size zw (layout units, screen height = 1)
uniform float uPad;
uniform vec2 uRot;    // cos, sin
uniform vec2 uScale;  // layout units -> clip space

layout( location = 0 ) in vec4 vPosition;
layout( location = 1 ) in vec2 vUV;

out vec2 local;
out vec2 world;

void main()
{
	vec2 corner = vPosition.xy; // -1..1
	local = corner * ( uRect.zw + uPad );
	world = uRect.xy + local;
	vec2 r = vec2( world.x * uRot.x - world.y * uRot.y, world.x * uRot.y + world.y * uRot.x );
	gl_Position = vec4( r * uScale, 0.0, 1.0 );
}
)";

static const char _fragmentShaderCode[] = R"(#version 410 core
uniform sampler2D uPhoto;
uniform vec4 uRect;
uniform vec4 uCrop;     // uv origin xy, uv size zw (v grows downwards)
uniform vec3 uBorderColor;
uniform float uBorder;
uniform float uRadius;
uniform float uPixel;   // size of one screen pixel in layout units
uniform float uAlpha;
uniform float uSoft;    // > 0: this pass draws the shadow
uniform vec4 uEdge;     // axis xy, half length, fade length

in vec2 local;
in vec2 world;
out vec4 fragColor;

float roundRect( vec2 p, vec2 b, float r )
{
	vec2 q = abs( p ) - b + r;
	return min( max( q.x, q.y ), 0.0 ) + length( max( q, 0.0 ) ) - r;
}

void main()
{
	float d = roundRect( local, uRect.zw, uRadius );
	float alpha = uAlpha;
	if( uEdge.w > 0.0 )
		alpha *= smoothstep( 0.0, uEdge.w, uEdge.z - abs( dot( world, uEdge.xy ) ) );

	if( uSoft > 0.0 )
	{
		float s = 1.0 - smoothstep( -uSoft, uSoft, d );
		fragColor = vec4( 0.0, 0.0, 0.0, s * alpha );
		return;
	}

	float cover = clamp( 0.5 - d / uPixel, 0.0, 1.0 );
	vec2 t = clamp( vec2( 0.5 + 0.5 * local.x / uRect.z, 0.5 - 0.5 * local.y / uRect.w ), 0.0, 1.0 );
	vec4 col = texture( uPhoto, uCrop.xy + t * uCrop.zw, -0.5 ); // premultiplied
	if( uBorder > 0.0 )
	{
		float b = clamp( 0.5 + ( d + uBorder ) / uPixel, 0.0, 1.0 );
		col = mix( col, vec4( uBorderColor, 1.0 ), b );
	}
	fragColor = col * ( cover * alpha );
}
)";

// ---------------------------------------------------------------- small helpers
static uint32_t Hash( uint32_t x )
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

struct Rng
{
	uint32_t state;
	explicit Rng( uint32_t seed ) : state( Hash( seed + 0x9e3779b9u ) ) {}
	uint32_t Next()
	{
		state += 0x9e3779b9u;
		return Hash( state );
	}
	int Below( int n ) { return (int)( Next() % (uint32_t)n ); }
};

static int PosMod( int a, int m )
{
	int r = a % m;
	return r < 0 ? r + m : r;
}
static int FloorDiv( int a, int m )
{
	return ( a - PosMod( a, m ) ) / m;
}
static double Frac( double v )
{
	return v - std::floor( v );
}
static float Clamp( float v, float lo, float hi )
{
	return v < lo ? lo : ( v > hi ? hi : v );
}

static char LowerAscii( char c )
{
	return c >= 'A' && c <= 'Z' ? (char)( c + 32 ) : c;
}
static bool IsDigit( char c )
{
	return c >= '0' && c <= '9';
}

// IMG_2 before IMG_10, case does not matter
static bool NaturalLess( const std::string& a, const std::string& b )
{
	size_t i = 0, j = 0;
	while( i < a.size() && j < b.size() )
	{
		if( IsDigit( a[ i ] ) && IsDigit( b[ j ] ) )
		{
			while( i < a.size() && a[ i ] == '0' ) i++;
			while( j < b.size() && b[ j ] == '0' ) j++;
			size_t si = i, sj = j;
			while( i < a.size() && IsDigit( a[ i ] ) ) i++;
			while( j < b.size() && IsDigit( b[ j ] ) ) j++;
			if( i - si != j - sj )
				return i - si < j - sj;
			int c = a.compare( si, i - si, b, sj, j - sj );
			if( c != 0 )
				return c < 0;
		}
		else
		{
			unsigned char x = (unsigned char)LowerAscii( a[ i ] ), y = (unsigned char)LowerAscii( b[ j ] );
			if( x != y )
				return x < y;
			i++;
			j++;
		}
	}
	if( a.size() - i != b.size() - j )
		return a.size() - i < b.size() - j;
	return a < b;
}

// ---------------------------------------------------------------- files
#if defined( _WIN32 )
// Hosts hand over UTF-8; fall back to the system code page if the bytes are not valid UTF-8.
static std::wstring Widen( const std::string& s )
{
	if( s.empty() )
		return std::wstring();
	UINT cp     = CP_UTF8;
	DWORD flags = MB_ERR_INVALID_CHARS;
	int n       = MultiByteToWideChar( cp, flags, s.c_str(), (int)s.size(), nullptr, 0 );
	if( n <= 0 )
	{
		cp    = CP_ACP;
		flags = 0;
		n     = MultiByteToWideChar( cp, flags, s.c_str(), (int)s.size(), nullptr, 0 );
	}
	if( n <= 0 )
		return std::wstring();
	std::wstring w( (size_t)n, L'\0' );
	MultiByteToWideChar( cp, flags, s.c_str(), (int)s.size(), &w[ 0 ], n );
	return w;
}
static std::string Narrow( const std::wstring& w )
{
	if( w.empty() )
		return std::string();
	int n = WideCharToMultiByte( CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr );
	if( n <= 0 )
		return std::string();
	std::string s( (size_t)n, '\0' );
	WideCharToMultiByte( CP_UTF8, 0, w.c_str(), (int)w.size(), &s[ 0 ], n, nullptr, nullptr );
	return s;
}
static FILE* OpenRead( const std::string& path )
{
	return _wfopen( Widen( path ).c_str(), L"rb" );
}
static bool IsDirectory( const std::string& path )
{
	DWORD a = GetFileAttributesW( Widen( path ).c_str() );
	return a != INVALID_FILE_ATTRIBUTES && ( a & FILE_ATTRIBUTE_DIRECTORY ) != 0;
}
static std::vector< std::string > ListFiles( const std::string& dir )
{
	std::vector< std::string > out;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW( Widen( dir + "\\*" ).c_str(), &fd );
	if( h == INVALID_HANDLE_VALUE )
		return out;
	do
	{
		if( fd.dwFileAttributes & ( FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN ) )
			continue;
		out.push_back( Narrow( fd.cFileName ) );
	} while( FindNextFileW( h, &fd ) );
	FindClose( h );
	return out;
}
static const char kSlash = '\\';
#else
static FILE* OpenRead( const std::string& path )
{
	return fopen( path.c_str(), "rb" );
}
static bool IsDirectory( const std::string& path )
{
	struct stat st;
	return stat( path.c_str(), &st ) == 0 && S_ISDIR( st.st_mode );
}
static std::vector< std::string > ListFiles( const std::string& dir )
{
	std::vector< std::string > out;
	DIR* d = opendir( dir.c_str() );
	if( d == nullptr )
		return out;
	while( dirent* e = readdir( d ) )
		out.push_back( e->d_name );
	closedir( d );
	return out;
}
static const char kSlash = '/';
#endif

static bool IsPhotoName( const std::string& name )
{
	if( name.empty() || name[ 0 ] == '.' ) // also skips the "._IMG" files macOS leaves on USB sticks
		return false;
	size_t dot = name.find_last_of( '.' );
	if( dot == std::string::npos )
		return false;
	std::string ext;
	for( size_t i = dot + 1; i < name.size(); i++ )
		ext += LowerAscii( name[ i ] );
	return ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "bmp";
}

static std::vector< std::string > FindPhotos( std::string path )
{
	while( !path.empty() && ( path.back() == '"' || path.back() == ' ' ) )
		path.pop_back();
	while( !path.empty() && ( path.front() == '"' || path.front() == ' ' ) )
		path.erase( path.begin() );
	std::vector< std::string > out;
	if( path.empty() )
		return out;
	std::string dir = path;
	if( !IsDirectory( path ) )
	{
		size_t cut = path.find_last_of( "/\\" );
		if( cut == std::string::npos )
			return out;
		dir = path.substr( 0, cut );
	}
	while( dir.size() > 1 && ( dir.back() == '/' || dir.back() == '\\' ) )
		dir.pop_back();

	std::vector< std::string > names = ListFiles( dir );
	std::sort( names.begin(), names.end(), NaturalLess );
	for( const std::string& n : names )
	{
		if( IsPhotoName( n ) )
			out.push_back( dir + kSlash + n );
		if( (int)out.size() >= kMaxPhotos )
			break;
	}
	return out;
}

// ---------------------------------------------------------------- decoding
// EXIF orientation (1..8). Cameras store vertical shots lying down plus this tag.
static int ExifOrientation( const uint8_t* d, size_t n )
{
	if( n < 4 || d[ 0 ] != 0xFF || d[ 1 ] != 0xD8 )
		return 1;
	size_t p = 2;
	while( p + 4 <= n && d[ p ] == 0xFF )
	{
		int marker = d[ p + 1 ];
		if( marker == 0xFF ) // fill byte
		{
			p++;
			continue;
		}
		if( marker == 0xDA || marker == 0xD9 )
			break;
		size_t len = ( (size_t)d[ p + 2 ] << 8 ) | d[ p + 3 ];
		if( len < 2 )
			break;
		if( marker == 0xE1 && len >= 16 && p + 2 + len <= n && memcmp( d + p + 4, "Exif\0\0", 6 ) == 0 )
		{
			const uint8_t* t = d + p + 10;
			size_t tn        = len - 8;
			bool le          = t[ 0 ] == 'I';
			auto u16         = [ & ]( size_t o ) -> uint32_t {
                return le ? ( t[ o ] | ( t[ o + 1 ] << 8 ) ) : ( ( t[ o ] << 8 ) | t[ o + 1 ] );
			};
			auto u32 = [ & ]( size_t o ) -> uint32_t {
				return le ? ( u16( o ) | ( u16( o + 2 ) << 16 ) ) : ( ( u16( o ) << 16 ) | u16( o + 2 ) );
			};
			size_t ifd = u32( 4 );
			if( ifd + 2 > tn )
				return 1;
			uint32_t count = u16( ifd );
			for( uint32_t i = 0; i < count; i++ )
			{
				size_t e = ifd + 2 + (size_t)i * 12;
				if( e + 12 > tn )
					break;
				if( u16( e ) == 0x0112 )
				{
					int o = (int)u16( e + 8 );
					return o >= 1 && o <= 8 ? o : 1;
				}
			}
			return 1;
		}
		p += 2 + len;
	}
	return 1;
}

// End of file is judged by position, not feof(): seeking past the end clears feof(), and
// stb_image would then loop for ever on a truncated JPEG.
struct Reader
{
	FILE* f;
	long size;
};
static int ReadCb( void* user, char* data, int size )
{
	return (int)fread( data, 1, (size_t)size, ( (Reader*)user )->f );
}
static void SkipCb( void* user, int n )
{
	fseek( ( (Reader*)user )->f, n, SEEK_CUR );
}
static int EofCb( void* user )
{
	Reader* r = (Reader*)user;
	return ftell( r->f ) >= r->size ? 1 : 0;
}

// Area average: no shimmer, whatever the reduction
static void Downscale( const uint8_t* src, int sw, int sh, std::vector< uint8_t >& dst, int dw, int dh )
{
	dst.resize( (size_t)dw * dh * 4 );
	struct Span { int first; std::vector< float > w; };
	auto spans = []( int s, int d ) {
		std::vector< Span > out( (size_t)d );
		double k = (double)s / d;
		for( int i = 0; i < d; i++ )
		{
			double a = i * k, b = ( i + 1 ) * k;
			int f = (int)a, l = (std::min)( s, (int)std::ceil( b - 1e-9 ) );
			out[ i ].first = f;
			for( int j = f; j < l; j++ )
				out[ i ].w.push_back( (float)( ( (std::min)( b, j + 1.0 ) - (std::max)( a, (double)j ) ) / k ) );
		}
		return out;
	};
	std::vector< Span > sx = spans( sw, dw ), sy = spans( sh, dh );
	std::vector< float > row( (size_t)dw * 4 ), acc( (size_t)dw * 4 );
	int rowIndex = -1;
	for( int y = 0; y < dh; y++ )
	{
		std::fill( acc.begin(), acc.end(), 0.0f );
		for( size_t j = 0; j < sy[ y ].w.size(); j++ )
		{
			int r = sy[ y ].first + (int)j;
			if( r != rowIndex )
			{
				const uint8_t* s = src + (size_t)r * sw * 4;
				for( int x = 0; x < dw; x++ )
				{
					float c0 = 0, c1 = 0, c2 = 0, c3 = 0;
					const uint8_t* p = s + (size_t)sx[ x ].first * 4;
					for( float w : sx[ x ].w )
					{
						c0 += w * p[ 0 ];
						c1 += w * p[ 1 ];
						c2 += w * p[ 2 ];
						c3 += w * p[ 3 ];
						p += 4;
					}
					float* o = &row[ (size_t)x * 4 ];
					o[ 0 ] = c0, o[ 1 ] = c1, o[ 2 ] = c2, o[ 3 ] = c3;
				}
				rowIndex = r;
			}
			float w = sy[ y ].w[ j ];
			for( size_t i = 0; i < acc.size(); i++ )
				acc[ i ] += w * row[ i ];
		}
		uint8_t* o = &dst[ (size_t)y * dw * 4 ];
		for( size_t i = 0; i < acc.size(); i++ )
			o[ i ] = (uint8_t)Clamp( acc[ i ] + 0.5f, 0.0f, 255.0f );
	}
}

static void ApplyOrientation( std::vector< uint8_t >& px, int& w, int& h, int o )
{
	if( o <= 1 )
		return;
	int nw = o >= 5 ? h : w, nh = o >= 5 ? w : h;
	std::vector< uint8_t > out( px.size() );
	for( int y = 0; y < nh; y++ )
		for( int x = 0; x < nw; x++ )
		{
			int sx, sy;
			switch( o )
			{
			case 2: sx = w - 1 - x; sy = y; break;
			case 3: sx = w - 1 - x; sy = h - 1 - y; break;
			case 4: sx = x; sy = h - 1 - y; break;
			case 5: sx = y; sy = x; break;
			case 6: sx = y; sy = h - 1 - x; break;
			case 7: sx = w - 1 - y; sy = h - 1 - x; break;
			default: sx = w - 1 - y; sy = x; break; // 8
			}
			memcpy( &out[ ( (size_t)y * nw + x ) * 4 ], &px[ ( (size_t)sy * w + sx ) * 4 ], 4 );
		}
	px.swap( out );
	w = nw;
	h = nh;
}

// ---------------------------------------------------------------- photo set (one folder)
struct Photo
{
	enum State { WAITING, DECODED, FAILED };
	std::string path;
	float aspect    = 1.0f; // after orientation
	int orientation = 1;
	std::atomic< int > state{ WAITING };
	// written by a worker before state becomes DECODED, read by the render thread after
	std::vector< uint8_t > pixels;
	int w = 0, h = 0;
	// render thread only
	GLuint tex = 0;
	float fade = 0.0f;
};

struct PhotoSet
{
	std::string source;
	std::vector< std::unique_ptr< Photo > > photos; // fixed once scanned is true
	std::atomic< bool > scanned{ false };
	std::atomic< bool > cancel{ false };
	std::atomic< bool > finished{ false };
	std::atomic< int > next{ 0 };
	std::atomic< long long > pending{ 0 };
	std::thread thread;

	void Start( const std::string& path )
	{
		source = path;
		thread = std::thread( [ this ] {
			Run();
			finished = true;
		} );
	}
	~PhotoSet()
	{
		cancel = true;
		if( thread.joinable() )
			thread.join();
	}

private:
	void Run()
	{
		for( const std::string& path : FindPhotos( source ) )
		{
			if( cancel )
				return;
			FILE* f = OpenRead( path );
			if( f == nullptr )
				continue;
			std::vector< uint8_t > head( 128 * 1024 );
			head.resize( fread( head.data(), 1, head.size(), f ) );
			fseek( f, 0, SEEK_END );
			Reader reader = { f, ftell( f ) };
			fseek( f, 0, SEEK_SET );
			stbi_io_callbacks cb = { ReadCb, SkipCb, EofCb };
			int w = 0, h = 0, comp = 0;
			bool ok = stbi_info_from_callbacks( &cb, &reader, &w, &h, &comp ) != 0;
			fclose( f );
			if( !ok || w <= 0 || h <= 0 )
				continue;
			std::unique_ptr< Photo > p( new Photo );
			p->path        = path;
			p->orientation = ExifOrientation( head.data(), head.size() );
			p->aspect      = p->orientation >= 5 ? (float)h / w : (float)w / h;
			photos.push_back( std::move( p ) );
		}
		scanned = true;
		if( photos.empty() )
			return;

		double side = std::sqrt( kVramBudget / ( (double)photos.size() * 4.0 * 0.7 ) );
		int maxSide = (int)(std::max)( (double)kMinSide, (std::min)( (double)kMaxSide, side ) );

		unsigned int cores = std::thread::hardware_concurrency();
		int workers        = cores >= 8 ? 4 : ( cores >= 4 ? 2 : 1 ); // leave the CPU to Resolume
		std::vector< std::thread > pool;
		for( int i = 1; i < workers; i++ )
			pool.emplace_back( [ this, maxSide ] { Work( maxSide ); } );
		Work( maxSide );
		for( std::thread& t : pool )
			t.join();
	}

	void Work( int maxSide )
	{
		while( !cancel )
		{
			int i = next++;
			if( i >= (int)photos.size() )
				return;
			while( !cancel && pending > kPendingBytes )
				std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) );
			if( cancel )
				return;
			Photo& p = *photos[ (size_t)i ];
			bool ok  = false;
			try
			{
				ok = Decode( p, maxSide );
			}
			catch( const std::bad_alloc& )
			{
				ok = false;
			}
			if( ok )
				pending += (long long)p.pixels.size();
			p.state.store( ok ? Photo::DECODED : Photo::FAILED, std::memory_order_release );
		}
	}

	static bool Decode( Photo& p, int maxSide )
	{
		std::vector< uint8_t > file;
		FILE* f = OpenRead( p.path );
		if( f == nullptr )
			return false;
		fseek( f, 0, SEEK_END );
		long size = ftell( f );
		fseek( f, 0, SEEK_SET );
		if( size > 0 )
		{
			file.resize( (size_t)size );
			file.resize( fread( file.data(), 1, file.size(), f ) );
		}
		fclose( f );
		if( file.empty() )
			return false;

		int w = 0, h = 0, comp = 0;
		std::unique_ptr< stbi_uc, void ( * )( void* ) > img(
			stbi_load_from_memory( file.data(), (int)file.size(), &w, &h, &comp, 4 ), stbi_image_free );
		if( !img )
			return false;
		std::vector< uint8_t >().swap( file );

		size_t count = (size_t)w * h;
		if( comp == 2 || comp == 4 ) // premultiply, so transparent edges do not get dark or light halos
			for( size_t i = 0; i < count; i++ )
			{
				uint8_t* c = img.get() + i * 4;
				for( int k = 0; k < 3; k++ )
					c[ k ] = (uint8_t)( ( c[ k ] * c[ 3 ] + 127 ) / 255 );
			}

		int longest = (std::max)( w, h );
		if( longest > maxSide )
		{
			int dw = (std::max)( 1, (int)( (double)w * maxSide / longest + 0.5 ) );
			int dh = (std::max)( 1, (int)( (double)h * maxSide / longest + 0.5 ) );
			Downscale( img.get(), w, h, p.pixels, dw, dh );
			w = dw;
			h = dh;
		}
		else
			p.pixels.assign( img.get(), img.get() + count * 4 );
		img.reset();
		ApplyOrientation( p.pixels, w, h, p.orientation );
		p.w = w;
		p.h = h;
		return true;
	}
};

// ---------------------------------------------------------------- plugin
struct Tile
{
	float cx, cy, hw, hh;
	int photo;
};

class PhotoCarousel : public CFFGLPlugin
{
public:
	PhotoCarousel();
	~PhotoCarousel() override {}

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int index, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	FFResult SetTextParameter( unsigned int index, const char* value ) override;
	char* GetTextParameter( unsigned int index ) override;

private:
	typedef std::unique_ptr< PhotoSet > SetPtr;

	void AddRanged( unsigned int index, const char* name, unsigned int type, float def, float mn, float mx );
	void AddOption( unsigned int index, const char* name, const char* const* names, unsigned int n, float def );
	void UpdateVisibility( bool raise );
	int Opt( unsigned int index ) const { return (int)( params[ index ] + 0.5f ); }
	bool Cropping() const { return Opt( PT_FIT ) == FIT_CROP || ( Opt( PT_FIT ) == FIT_AUTO && Opt( PT_LAYOUT ) == LAYOUT_MOSAIC ); }

	double Tick();
	void UpdateSets( float dt );
	bool UploadOne( PhotoSet& set );
	void FreeTextures( PhotoSet& set );
	void Retire( SetPtr& set );
	void BuildOrder();
	void BuildLines( float aspect, float extX, float extY, float step );
	void BuildMosaic( float aspect, float extX, float extY, float step );
	void BuildMosaicPattern( int n );

	FFGLShader shader;
	FFGLScreenQuad quad;
	struct
	{
		GLint rect, pad, rot, scale, photo, crop, borderColor, border, radius, pixel, alpha, soft, edge;
	} loc;

	float params[ PT_COUNT ];

	std::mutex pathMutex; // the host may set the file from another thread
	std::string filePath;
	bool wantLoad = false;

	SetPtr current, incoming;
	std::vector< SetPtr > retired; // cancelled loads still finishing their last photo
	float setFade = 1.0f;

	uint32_t seed = 1;
	std::vector< int > order; // usable photos of `current`, in playing order
	std::vector< Tile > tiles;
	float tileBase = 0.5f;   // reference size for the corner radius

	// motion
	bool clockStarted = false;
	std::chrono::steady_clock::time_point clockStart;
	double realTime = 0.0, smoothTime = 0.0, smoothDt = 1.0 / 60.0;
	float velocity = 0.0f;
	double linePhase[ kMaxLines ]; // in loops, 0..1
	double mosaicPhase = 0.0;

	// mosaic pattern cache
	struct Cell { int x, y, size, slot; };
	std::vector< Cell > cells;
	int patternN        = -1;
	int patternBig      = -1;
	uint32_t patternSeed = 0;
};

static CFFGLPluginInfo PluginInfo(
	PluginFactory< PhotoCarousel >,
	"CVPC",
	"CODICE Carousel", // FFGL keeps 16 characters
	2, 1,              // API
	1, 0,              // plugin version
	FF_SOURCE,
	"Photo carousel: pick any photo and the whole folder plays as strip, multi strip, columns or mosaic",
	"CODICE VISUAL - David Salinas" );

PhotoCarousel::PhotoCarousel()
{
	SetMinInputs( 0 );
	SetMaxInputs( 0 );
	for( unsigned int i = 0; i < PT_COUNT; i++ )
		params[ i ] = 0.0f;
	for( int i = 0; i < kMaxLines; i++ )
		linePhase[ i ] = Hash( (uint32_t)i + 77u ) / 4294967296.0;
	linePhase[ 0 ] = 0.0;

	// ---- Photos
	SetFileParamInfo( PT_FILE, "Pick Any Photo", { "jpg", "jpeg", "png", "bmp" }, "" );
	SetParamInfo( PT_RELOAD, "Reload Folder", FF_TYPE_EVENT, false );
	AddOption( PT_ORDER, "Order", kOrderNames, 2, 0.0f );
	SetParamInfo( PT_SHUFFLE, "Shuffle", FF_TYPE_EVENT, false );

	// ---- Layout
	AddOption( PT_LAYOUT, "Layout", kLayoutNames, 4, 0.0f );
	AddOption( PT_AXIS, "Axis", kAxisNames, 2, 0.0f );
	AddRanged( PT_ROWS, "Rows", FF_TYPE_INTEGER, 3.0f, 2.0f, 5.0f );
	AddRanged( PT_COLUMNS, "Columns", FF_TYPE_INTEGER, 5.0f, 2.0f, 8.0f );
	AddRanged( PT_BIG, "Big Photos", FF_TYPE_STANDARD, 0.6f, 0.0f, 1.0f );
	AddOption( PT_FIT, "Fit", kFitNames, 3, 0.0f );
	AddOption( PT_FORMAT, "Format", kFormatNames, 5, 2.0f );
	AddRanged( PT_FOCUS, "Crop Focus", FF_TYPE_STANDARD, 0.3f, 0.0f, 1.0f );
	AddRanged( PT_SIZE, "Size", FF_TYPE_STANDARD, 1.0f, 0.2f, 1.6f );
	AddRanged( PT_GAP, "Gap", FF_TYPE_STANDARD, 0.02f, 0.0f, 0.15f );
	AddRanged( PT_ZOOM, "Zoom", FF_TYPE_STANDARD, 1.0f, 0.3f, 3.0f );
	AddRanged( PT_TILT, "Tilt", FF_TYPE_STANDARD, 0.0f, -45.0f, 45.0f );

	// ---- Motion
	AddRanged( PT_SPEED, "Speed", FF_TYPE_STANDARD, 0.3f, 0.0f, 1.0f );
	AddOption( PT_DIRECTION, "Direction", kDirectionNames, 2, 0.0f );
	SetParamInfo( PT_ALTERNATE, "Alternate", FF_TYPE_BOOLEAN, true );
	params[ PT_ALTERNATE ] = 1.0f;
	AddRanged( PT_VARIATION, "Speed Variation", FF_TYPE_STANDARD, 0.35f, 0.0f, 1.0f );

	// ---- Look
	AddRanged( PT_RADIUS, "Corner Radius", FF_TYPE_STANDARD, 0.06f, 0.0f, 1.0f );
	AddRanged( PT_BORDER, "Border", FF_TYPE_STANDARD, 0.0f, 0.0f, 0.02f );
	SetParamInfo( PT_RED, "Border Color", FF_TYPE_RED, 1.0f );
	SetParamInfo( PT_GREEN, "Border Green", FF_TYPE_GREEN, 1.0f );
	SetParamInfo( PT_BLUE, "Border Blue", FF_TYPE_BLUE, 1.0f );
	params[ PT_RED ] = params[ PT_GREEN ] = params[ PT_BLUE ] = 1.0f;
	AddRanged( PT_SHADOW, "Shadow", FF_TYPE_STANDARD, 0.0f, 0.0f, 1.0f );
	AddRanged( PT_EDGE, "Edge Fade", FF_TYPE_STANDARD, 0.0f, 0.0f, 1.0f );

	for( unsigned int i = PT_FILE; i <= PT_SHUFFLE; i++ )
		SetParamGroup( i, "Photos" );
	for( unsigned int i = PT_LAYOUT; i <= PT_TILT; i++ )
		SetParamGroup( i, "Layout" );
	for( unsigned int i = PT_SPEED; i <= PT_VARIATION; i++ )
		SetParamGroup( i, "Motion" );
	for( unsigned int i = PT_RADIUS; i <= PT_EDGE; i++ )
		SetParamGroup( i, "Look" );

	UpdateVisibility( false );
}

void PhotoCarousel::AddRanged( unsigned int index, const char* name, unsigned int type, float def, float mn, float mx )
{
	SetParamInfo( index, name, type, def );
	ParamInfo* info = FindParamInfo( index );
	if( info != nullptr )
		info->defaultFloatVal = def; // SetParamInfo clamps to 0..1
	SetParamRange( index, mn, mx );
	params[ index ] = def;
}

void PhotoCarousel::AddOption( unsigned int index, const char* name, const char* const* names, unsigned int n, float def )
{
	SetOptionParamInfo( index, name, n, def );
	for( unsigned int i = 0; i < n; i++ )
		SetParamElementInfo( index, i, names[ i ], (float)i );
	params[ index ] = def;
}

// Only show the parameters that do something with the current choices.
void PhotoCarousel::UpdateVisibility( bool raise )
{
	int layout = Opt( PT_LAYOUT );
	bool lines = layout == LAYOUT_MULTI || layout == LAYOUT_COLUMNS;
	SetParamVisibility( PT_SHUFFLE, Opt( PT_ORDER ) == 1, raise );
	SetParamVisibility( PT_AXIS, !lines, raise );
	SetParamVisibility( PT_ROWS, layout == LAYOUT_MULTI, raise );
	SetParamVisibility( PT_COLUMNS, layout == LAYOUT_COLUMNS || layout == LAYOUT_MOSAIC, raise );
	SetParamVisibility( PT_BIG, layout == LAYOUT_MOSAIC, raise );
	SetParamVisibility( PT_FORMAT, Cropping() || layout == LAYOUT_MOSAIC, raise );
	SetParamVisibility( PT_FOCUS, Cropping(), raise );
	SetParamVisibility( PT_SIZE, layout == LAYOUT_STRIP, raise );
	SetParamVisibility( PT_ALTERNATE, lines, raise );
	SetParamVisibility( PT_VARIATION, lines, raise );
}

FFResult PhotoCarousel::InitGL( const FFGLViewportStruct* vp )
{
	if( !shader.Compile( _vertexShaderCode, _fragmentShaderCode ) || !quad.Initialise() )
	{
		DeInitGL();
		return FF_FAIL;
	}
	GLuint id       = shader.GetGLID();
	loc.rect        = glGetUniformLocation( id, "uRect" );
	loc.pad         = glGetUniformLocation( id, "uPad" );
	loc.rot         = glGetUniformLocation( id, "uRot" );
	loc.scale       = glGetUniformLocation( id, "uScale" );
	loc.photo       = glGetUniformLocation( id, "uPhoto" );
	loc.crop        = glGetUniformLocation( id, "uCrop" );
	loc.borderColor = glGetUniformLocation( id, "uBorderColor" );
	loc.border      = glGetUniformLocation( id, "uBorder" );
	loc.radius      = glGetUniformLocation( id, "uRadius" );
	loc.pixel       = glGetUniformLocation( id, "uPixel" );
	loc.alpha       = glGetUniformLocation( id, "uAlpha" );
	loc.soft        = glGetUniformLocation( id, "uSoft" );
	loc.edge        = glGetUniformLocation( id, "uEdge" );
	return CFFGLPlugin::InitGL( vp );
}

FFResult PhotoCarousel::DeInitGL()
{
	shader.FreeGLResources();
	quad.Release();
	for( SetPtr* s : { &current, &incoming } )
		if( *s )
		{
			FreeTextures( **s );
			( *s )->cancel = true;
		}
	current.reset();
	incoming.reset();
	retired.clear();
	order.clear();
	{
		std::lock_guard< std::mutex > lock( pathMutex );
		wantLoad = !filePath.empty(); // InitGL may follow again
	}
	return FF_SUCCESS;
}

// ---------------------------------------------------------------- parameters in / out
FFResult PhotoCarousel::SetFloatParameter( unsigned int index, float value )
{
	if( index >= PT_COUNT || index == PT_FILE )
		return FF_FAIL;
	if( index == PT_RELOAD || index == PT_SHUFFLE )
	{
		bool pressed = value > 0.5f && params[ index ] <= 0.5f;
		params[ index ] = value;
		if( pressed && index == PT_RELOAD )
		{
			std::lock_guard< std::mutex > lock( pathMutex );
			wantLoad = !filePath.empty();
		}
		if( pressed && index == PT_SHUFFLE )
			seed++;
		return FF_SUCCESS;
	}
	params[ index ] = value;
	if( index == PT_LAYOUT || index == PT_FIT || index == PT_ORDER )
		UpdateVisibility( true );
	return FF_SUCCESS;
}

float PhotoCarousel::GetFloatParameter( unsigned int index )
{
	return index < PT_COUNT ? params[ index ] : 0.0f;
}

FFResult PhotoCarousel::SetTextParameter( unsigned int index, const char* value )
{
	if( index != PT_FILE )
		return FF_FAIL;
	std::string path = value != nullptr ? value : "";
	std::lock_guard< std::mutex > lock( pathMutex );
	if( path != filePath )
	{
		filePath = path;
		wantLoad = !path.empty();
	}
	return FF_SUCCESS;
}

char* PhotoCarousel::GetTextParameter( unsigned int index )
{
	if( index != PT_FILE )
		return (char*)FF_FAIL;
	return const_cast< char* >( filePath.c_str() );
}

// ---------------------------------------------------------------- time
// The host does not call at perfectly even intervals. Moving by the raw interval makes slow
// scrolls judder, so move by a filtered interval that is gently steered to the real time.
double PhotoCarousel::Tick()
{
	auto now = std::chrono::steady_clock::now();
	if( !clockStarted )
	{
		clockStarted = true;
		clockStart   = now;
		realTime = smoothTime = 0.0;
		return 0.0;
	}
	double t   = std::chrono::duration< double >( now - clockStart ).count();
	double raw = t - realTime;
	realTime   = t;
	if( raw > 0.15 || raw <= 0.0 ) // clip was stopped, or a hiccup: carry on from here
	{
		smoothTime = realTime;
		return smoothDt;
	}
	smoothDt += ( raw - smoothDt ) * 0.06;
	double dt = smoothDt + ( realTime - ( smoothTime + smoothDt ) ) * 0.03;
	if( dt < 0.0 )
		dt = 0.0;
	smoothTime += dt;
	return dt;
}

// ---------------------------------------------------------------- loading
void PhotoCarousel::FreeTextures( PhotoSet& set )
{
	if( !set.scanned )
		return;
	for( std::unique_ptr< Photo >& p : set.photos )
		if( p->tex != 0 )
		{
			glDeleteTextures( 1, &p->tex );
			p->tex = 0;
		}
}

void PhotoCarousel::Retire( SetPtr& set )
{
	if( !set )
		return;
	FreeTextures( *set );
	set->cancel = true;
	retired.push_back( std::move( set ) );
}

// Uploads at most one photo. Returns true when nothing is left to wait for.
bool PhotoCarousel::UploadOne( PhotoSet& set )
{
	if( !set.scanned )
		return false;
	bool done = true;
	for( std::unique_ptr< Photo >& p : set.photos )
	{
		if( p->tex != 0 )
			continue;
		int state = p->state.load( std::memory_order_acquire );
		if( state == Photo::FAILED )
			continue;
		done = false;
		if( state != Photo::DECODED )
			continue;
		glGenTextures( 1, &p->tex );
		glBindTexture( GL_TEXTURE_2D, p->tex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, p->w, p->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p->pixels.data() );
		glGenerateMipmap( GL_TEXTURE_2D );
		glBindTexture( GL_TEXTURE_2D, 0 );
		set.pending -= (long long)p->pixels.size();
		std::vector< uint8_t >().swap( p->pixels );
		return false;
	}
	return done;
}

void PhotoCarousel::UpdateSets( float dt )
{
	std::string path;
	bool load = false;
	{
		std::lock_guard< std::mutex > lock( pathMutex );
		load     = wantLoad;
		wantLoad = false;
		path     = filePath;
	}
	if( load )
	{
		Retire( incoming );
		incoming.reset( new PhotoSet );
		incoming->Start( path );
	}
	for( size_t i = 0; i < retired.size(); )
	{
		if( retired[ i ]->finished )
			retired.erase( retired.begin() + (long)i );
		else
			i++;
	}

	if( incoming && incoming->scanned && incoming->photos.empty() )
		Retire( incoming ); // no photos there: keep showing what we have

	if( incoming && !current )
	{
		if( incoming->scanned )
		{
			current = std::move( incoming ); // first folder: photos appear as they load
			setFade = 1.0f;
		}
	}
	else if( incoming )
	{
		// changing folder live: keep the old one until the new one is complete, then dip
		if( UploadOne( *incoming ) )
		{
			setFade -= dt / 0.4f;
			if( setFade <= 0.0f )
			{
				Retire( current );
				current = std::move( incoming );
				setFade = 0.0f;
				for( std::unique_ptr< Photo >& p : current->photos )
					p->fade = 1.0f;
			}
		}
		return;
	}
	if( current )
	{
		UploadOne( *current );
		setFade = (std::min)( 1.0f, setFade + dt / 0.4f );
		for( std::unique_ptr< Photo >& p : current->photos )
			if( p->tex != 0 )
				p->fade = (std::min)( 1.0f, p->fade + dt / 0.6f );
	}
}

void PhotoCarousel::BuildOrder()
{
	order.clear();
	for( size_t i = 0; i < current->photos.size(); i++ )
		if( current->photos[ i ]->state.load( std::memory_order_acquire ) != Photo::FAILED )
			order.push_back( (int)i );
	if( Opt( PT_ORDER ) == 1 )
	{
		Rng rng( seed * 7919u );
		for( int i = (int)order.size() - 1; i > 0; i-- )
			std::swap( order[ (size_t)i ], order[ (size_t)rng.Below( i + 1 ) ] );
	}
}

// ---------------------------------------------------------------- layouts
// Strip, Multi Strip and Columns are all "lines of photos that loop".
// Units: screen height = 1, origin in the centre, y up. ext = half size to cover.
void PhotoCarousel::BuildLines( float aspect, float extX, float extY, float step )
{
	const int n      = (int)order.size();
	const int layout = Opt( PT_LAYOUT );
	const bool vert  = layout == LAYOUT_COLUMNS || ( layout == LAYOUT_STRIP && Opt( PT_AXIS ) == 1 );
	const float gap  = params[ PT_GAP ];

	int count = 1;
	float cross, pitch, firstCentre; // across the direction of travel
	if( layout == LAYOUT_STRIP )
	{
		cross       = 0.62f * params[ PT_SIZE ] * (std::min)( aspect, 1.0f );
		pitch       = cross + gap;
		firstCentre = 0.0f;
	}
	else
	{
		float span  = vert ? aspect : 1.0f;
		count       = vert ? (int)Clamp( (float)Opt( PT_COLUMNS ), 2.f, 8.f ) : (int)Clamp( (float)Opt( PT_ROWS ), 2.f, 5.f );
		pitch       = ( span + gap ) / count;
		cross       = (std::max)( pitch - gap, 0.01f );
		firstCentre = -0.5f * span + 0.5f * cross;
	}
	tileBase = cross;

	const bool crop      = Cropping();
	const float format   = kFormatAspect[ Opt( PT_FORMAT ) ];
	auto lengthOf        = [ & ]( int slot ) {
        float a = crop ? format : current->photos[ (size_t)order[ (size_t)slot ] ]->aspect;
        return vert ? cross / a : cross * a;
	};

	// Deal the photos out between the lines, always to the shortest one, so the same photo is
	// never on screen twice. If one round does not fill every line, go on dealing until it does,
	// keeping each copy away from the lines that already have that photo.
	const float visible = vert ? 1.0f : aspect;
	std::vector< std::vector< int > > line( (size_t)count );
	std::vector< float > len( (size_t)count, 0.0f );
	for( int i = 0; i < 20000; i++ )
	{
		if( i >= n && ( count == 1 || *std::min_element( len.begin(), len.end() ) >= visible * 1.05f ) )
			break;
		const int slot  = i % n;
		int best        = 0;
		float bestScore = 1e9f;
		for( int c = 0; c < count; c++ )
		{
			float score = len[ (size_t)c ];
			if( i >= n )
				for( int d = -1; d <= 1; d++ )
				{
					const std::vector< int >& l = line[ (size_t)PosMod( c + d, count ) ];
					if( std::find( l.begin(), l.end(), slot ) != l.end() )
						score += visible * ( d == 0 ? 2.0f : 0.7f );
				}
			if( score < bestScore - 1e-5f )
			{
				bestScore = score;
				best      = c;
			}
		}
		line[ (size_t)best ].push_back( slot );
		len[ (size_t)best ] += lengthOf( slot );
	}
	for( int c = 0; c < count; c++ )
		len[ (size_t)c ] += gap * line[ (size_t)c ].size();

	for( int c = 0; c < count; c++ )
	{
		float v = step;
		if( count > 1 )
		{
			float r = Hash( (uint32_t)c * 31u + 5u ) / 4294967296.0f * 2.0f - 1.0f;
			v *= 1.0f + 0.7f * params[ PT_VARIATION ] * r;
			if( params[ PT_ALTERNATE ] > 0.5f && ( c & 1 ) )
				v = -v;
		}
		linePhase[ c ] = Frac( linePhase[ c ] + (double)v / len[ (size_t)c ] );
	}

	const float extAlong = vert ? extY : extX, extAcross = vert ? extX : extY;
	int from = 0, to = 0;
	if( layout != LAYOUT_STRIP ) // walls cover the whole screen even when tilted or zoomed out
	{
		from = (int)std::floor( ( -extAcross - firstCentre - 0.5f * cross ) / pitch );
		to   = (int)std::ceil( ( extAcross - firstCentre + 0.5f * cross ) / pitch );
	}
	for( int row = from; row <= to; row++ )
	{
		float across = firstCentre + row * pitch;
		if( std::fabs( across ) - 0.5f * cross > extAcross )
			continue;
		const int c    = PosMod( row, count );
		const float L  = len[ (size_t)c ];
		double phase   = Frac( linePhase[ c ] + 0.37 * FloorDiv( row, count ) );
		float start    = -(float)( phase * L );
		start -= std::ceil( ( start + extAlong ) / L ) * L; // at or before the visible edge
		float pos = start;
		while( pos < extAlong )
			for( int slot : line[ (size_t)c ] )
			{
				float l = lengthOf( slot );
				if( pos + l > -extAlong && pos < extAlong )
				{
					float mid = pos + 0.5f * l;
					Tile t;
					t.cx    = vert ? across : mid;
					t.cy    = vert ? -mid : -across; // row 0 on top, first photo on top
					t.hw    = 0.5f * ( vert ? cross : l );
					t.hh    = 0.5f * ( vert ? l : cross );
					t.photo = order[ (size_t)slot ];
					tiles.push_back( t );
				}
				pos += l + gap;
			}
	}
}

// A kTorus x kTorus pattern that wraps on both sides, with some double size photos. Each photo
// goes as far as possible from its own copies.
void PhotoCarousel::BuildMosaicPattern( int n )
{
	int big = (int)( params[ PT_BIG ] * 24.0f + 0.5f );
	if( n == patternN && big == patternBig && seed == patternSeed )
		return;
	patternN    = n;
	patternBig  = big;
	patternSeed = seed;

	const int T = kTorus;
	auto gapOn  = [ T ]( int a, int b ) {
        int d = std::abs( a - b );
        return (std::min)( d, T - d );
	};
	std::vector< Cell > bigs;
	Rng rng( seed * 104729u + 11u );
	if( big > 0 )
		bigs.push_back( { 1, 0, 2, 0 } ); // one in view from the first frame
	while( (int)bigs.size() < big )
	{
		// of many random spots take the one furthest from the others: evenly spread, never touching
		Cell best    = { 0, 0, 2, 0 };
		int bestDist = 0;
		for( int tries = 0; tries < 80; tries++ )
		{
			Cell b   = { rng.Below( T ), rng.Below( T ), 2, 0 };
			int dist = 1 << 20;
			for( const Cell& o : bigs )
			{
				int dx = gapOn( o.x, b.x ), dy = gapOn( o.y, b.y );
				dist = (std::min)( dist, dx < 3 && dy < 3 ? 0 : dx * dx + dy * dy );
			}
			if( dist > bestDist )
			{
				bestDist = dist;
				best     = b;
			}
		}
		if( bestDist == 0 )
			break; // full
		bigs.push_back( best );
	}
	std::vector< int > used( (size_t)( T * T ), 0 );
	for( const Cell& b : bigs )
		for( int k = 0; k < 4; k++ )
			used[ (size_t)( ( b.y + k / 2 ) % T * T + ( b.x + k % 2 ) % T ) ] = 1;
	cells = bigs;
	for( int y = 0; y < T; y++ )
		for( int x = 0; x < T; x++ )
			if( !used[ (size_t)( y * T + x ) ] )
				cells.push_back( { x, y, 1, 0 } );
	std::sort( cells.begin(), cells.end(), []( const Cell& a, const Cell& b ) { return a.y != b.y ? a.y < b.y : a.x < b.x; } );

	std::vector< std::vector< int > > uses( (size_t)n );
	for( size_t i = 0; i < cells.size(); i++ )
	{
		size_t least = uses[ 0 ].size();
		for( const std::vector< int >& u : uses )
			least = (std::min)( least, u.size() );
		float bestScore = -1.0f;
		int best        = 0;
		for( int k = 0; k < n; k++ )
		{
			int p = ( k + (int)i ) % n;
			if( uses[ (size_t)p ].size() > least + 1 )
				continue;
			float nearest = 1e9f;
			for( int j : uses[ (size_t)p ] )
			{
				const Cell &a = cells[ i ], &b = cells[ (size_t)j ];
				float dx = (float)gapOn( a.x, b.x ), dy = (float)gapOn( a.y, b.y );
				nearest = (std::min)( nearest, dx * dx + dy * dy );
			}
			if( nearest > bestScore )
			{
				bestScore = nearest;
				best      = p;
			}
		}
		cells[ i ].slot = best;
		uses[ (size_t)best ].push_back( (int)i );
	}
}

void PhotoCarousel::BuildMosaic( float aspect, float extX, float extY, float step )
{
	BuildMosaicPattern( (int)order.size() );
	const bool vert   = Opt( PT_AXIS ) == 1;
	const float gap   = params[ PT_GAP ];
	const float cols  = Clamp( (float)Opt( PT_COLUMNS ), 2.f, 8.f );
	const float px    = ( aspect + gap ) / cols;
	const float w     = (std::max)( px - gap, 0.01f );
	const float h     = w / kFormatAspect[ Opt( PT_FORMAT ) ];
	const float py    = h + gap;
	const float loopX = kTorus * px, loopY = kTorus * py;
	const bool crop   = Cropping();
	tileBase          = (std::min)( w, h );

	mosaicPhase = Frac( mosaicPhase + (double)step / ( vert ? loopY : loopX ) );
	// column 0 starts at the left edge; moving left / up as the phase grows
	const float ox = -0.5f * aspect - ( vert ? 0.0f : (float)( mosaicPhase * loopX ) );
	const float oy = 0.5f + ( vert ? (float)( mosaicPhase * loopY ) : 0.0f );

	for( const Cell& c : cells )
	{
		const float tw = c.size * px - gap, th = c.size * py - gap;
		const float x0 = ox + c.x * px, y0 = oy - c.y * py; // top left
		int ix0 = (int)std::ceil( ( -extX - tw - x0 ) / loopX ), ix1 = (int)std::floor( ( extX - x0 ) / loopX );
		int iy0 = (int)std::ceil( ( -extY - y0 ) / loopY ), iy1 = (int)std::floor( ( extY + th - y0 ) / loopY );
		for( int iy = iy0; iy <= iy1; iy++ )
			for( int ix = ix0; ix <= ix1; ix++ )
			{
				Tile t;
				t.photo = order[ (size_t)c.slot ];
				t.hw    = 0.5f * tw;
				t.hh    = 0.5f * th;
				t.cx    = x0 + ix * loopX + t.hw;
				t.cy    = y0 + iy * loopY - t.hh;
				if( !crop ) // whole photo inside its cell
				{
					float a = current->photos[ (size_t)t.photo ]->aspect;
					if( a > t.hw / t.hh )
						t.hh = t.hw / a;
					else
						t.hw = t.hh * a;
				}
				tiles.push_back( t );
			}
	}
}

// ---------------------------------------------------------------- render
FFResult PhotoCarousel::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	const float dt = (float)Tick();

	GLint unpack = 4;
	glGetIntegerv( GL_UNPACK_ALIGNMENT, &unpack );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );

	ScopedShaderBinding shaderBinding( shader.GetGLID() );
	ScopedSamplerActivation activateSampler( 0 );
	UpdateSets( dt );
	glPixelStorei( GL_UNPACK_ALIGNMENT, unpack );

	GLfloat clear[ 4 ];
	glGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
	glClearColor( 0.f, 0.f, 0.f, 0.f );
	glClear( GL_COLOR_BUFFER_BIT );
	glClearColor( clear[ 0 ], clear[ 1 ], clear[ 2 ], clear[ 3 ] );

	// Speed 1 = 0.6 screen heights per second; squared so the slow end is easy to dial in
	float target = 0.6f * params[ PT_SPEED ] * params[ PT_SPEED ] * ( Opt( PT_DIRECTION ) == 1 ? -1.0f : 1.0f );
	velocity += ( target - velocity ) * ( 1.0f - std::exp( -dt / 0.25f ) );

	if( !current )
		return FF_SUCCESS;
	BuildOrder();
	if( order.empty() )
		return FF_SUCCESS;

	GLint vp[ 4 ];
	glGetIntegerv( GL_VIEWPORT, vp );
	if( vp[ 2 ] <= 0 || vp[ 3 ] <= 0 )
		return FF_SUCCESS;
	const float aspect = (float)vp[ 2 ] / vp[ 3 ];
	const float zoom   = Clamp( params[ PT_ZOOM ], 0.3f, 3.0f );
	const float tilt   = params[ PT_TILT ] * 3.14159265f / 180.0f;
	const float cs = std::cos( tilt ), sn = std::sin( tilt );
	const float hx = 0.5f * aspect / zoom, hy = 0.5f / zoom;
	const float extX = std::fabs( cs ) * hx + std::fabs( sn ) * hy;
	const float extY = std::fabs( sn ) * hx + std::fabs( cs ) * hy;

	// room for shadows of photos that are just outside
	const float soft = 0.028f, drop = 0.010f, margin = soft + drop;
	tiles.clear();
	const int layout = Opt( PT_LAYOUT );
	if( layout == LAYOUT_MOSAIC )
		BuildMosaic( aspect, extX + margin, extY + margin, velocity * dt );
	else
		BuildLines( aspect, extX + margin, extY + margin, velocity * dt );

	GLboolean blendWas = glIsEnabled( GL_BLEND );
	GLint srcRGB, dstRGB, srcA, dstA, eqRGB, eqA;
	glGetIntegerv( GL_BLEND_SRC_RGB, &srcRGB );
	glGetIntegerv( GL_BLEND_DST_RGB, &dstRGB );
	glGetIntegerv( GL_BLEND_SRC_ALPHA, &srcA );
	glGetIntegerv( GL_BLEND_DST_ALPHA, &dstA );
	glGetIntegerv( GL_BLEND_EQUATION_RGB, &eqRGB );
	glGetIntegerv( GL_BLEND_EQUATION_ALPHA, &eqA );
	glEnable( GL_BLEND );
	glBlendEquation( GL_FUNC_ADD );
	glBlendFunc( GL_ONE, GL_ONE_MINUS_SRC_ALPHA );

	const bool vert     = layout == LAYOUT_COLUMNS || ( layout != LAYOUT_MULTI && Opt( PT_AXIS ) == 1 );
	const float halfRun = vert ? extY : extX;
	const float pixel   = 1.0f / ( vp[ 3 ] * zoom );
	glUniform1i( loc.photo, 0 );
	glUniform2f( loc.rot, cs, sn );
	glUniform2f( loc.scale, 2.0f * zoom / aspect, 2.0f * zoom );
	glUniform1f( loc.pixel, pixel );
	glUniform3f( loc.borderColor, params[ PT_RED ], params[ PT_GREEN ], params[ PT_BLUE ] );
	glUniform1f( loc.border, params[ PT_BORDER ] );
	glUniform4f( loc.edge, vert ? 0.f : 1.f, vert ? 1.f : 0.f, halfRun, params[ PT_EDGE ] * halfRun );

	const float radius = params[ PT_RADIUS ] * 0.5f * tileBase;
	const float focus  = params[ PT_FOCUS ];

	// all shadows first, so no shadow falls on top of a neighbouring photo
	for( int pass = params[ PT_SHADOW ] > 0.001f ? 0 : 1; pass < 2; pass++ )
	{
		const bool shadow = pass == 0;
		glUniform1f( loc.soft, shadow ? soft : 0.0f );
		glUniform1f( loc.pad, shadow ? soft : 2.0f * pixel );
		for( const Tile& t : tiles )
		{
			const Photo& p = *current->photos[ (size_t)t.photo ];
			if( p.tex == 0 )
				continue;
			float alpha = p.fade * setFade * ( shadow ? 0.7f * params[ PT_SHADOW ] : 1.0f );
			if( alpha <= 0.0f )
				continue;
			glUniform4f( loc.rect, t.cx, t.cy - ( shadow ? drop : 0.0f ), t.hw, t.hh );
			glUniform1f( loc.radius, (std::min)( radius, (std::min)( t.hw, t.hh ) ) );
			glUniform1f( loc.alpha, alpha );
			if( !shadow )
			{
				float ta = t.hw / t.hh, su = 1.0f, sv = 1.0f;
				if( p.aspect > ta )
					su = ta / p.aspect;
				else
					sv = p.aspect / ta;
				// sideways from the centre; vertically a bit above it, where the faces are
				glUniform4f( loc.crop, 0.5f * ( 1.0f - su ), focus * ( 1.0f - sv ), su, sv );
				glBindTexture( GL_TEXTURE_2D, p.tex );
			}
			quad.Draw();
		}
	}
	glBindTexture( GL_TEXTURE_2D, 0 );

	glBlendFuncSeparate( srcRGB, dstRGB, srcA, dstA );
	glBlendEquationSeparate( eqRGB, eqA );
	if( !blendWas )
		glDisable( GL_BLEND );
	return FF_SUCCESS;
}
