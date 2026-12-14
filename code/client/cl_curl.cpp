/*
===========================================================================
Copyright (C) 2006 Tony J. White (tjw@tjw.org)

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#ifdef USE_CURL
extern "C" {
#include "client.h"
}

#include "client_cpp.h"
#include "../qcommon/dl_sources.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using fnql::CloseFile;
using fnql::FileWrite;

cvar_t *cl_cURLLib = nullptr;

#define ALLOWED_PROTOCOLS ( CURLPROTO_HTTP | CURLPROTO_HTTPS | CURLPROTO_FTP | CURLPROTO_FTPS )

#define ALLOWED_PROTOCOLS_STR "http,https,ftp,ftps"

namespace {

constexpr std::size_t kMaxMemoryFetchBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMaxProbeHtmlBytes = 512u * 1024u;

struct CurlEscapedStringDeleter {
	download_t *download;

	void operator()( char *ptr ) const
	{
		if ( ptr ) {
			download->func.free( ptr );
		}
	}
};

using ScopedCurlEscapedString = std::unique_ptr<char, CurlEscapedStringDeleter>;

std::unordered_map<std::string, std::vector<fnql::dl::DriveEntry>> gDriveFolderCache;
fnql::dl::PakManifest gCachedManifest;
bool gManifestFetched = false;
bool gManifestValid = false;
std::string gManifestCacheKey;

std::string CombineMirrorStrings( std::initializer_list<const char *> sources ) {
	std::string combined;
	for ( const char *s : sources ) {
		if ( !s || !*s ) {
			continue;
		}
		if ( !combined.empty() ) {
			combined.push_back( ' ' );
		}
		combined += s;
	}
	return combined;
}

std::vector<fnql::dl::PakVersionSnapshot> CollectClientPakSnapshots() {
	std::vector<fnql::dl::PakVersionSnapshot> result;
	constexpr int kMaxPaks = 256;
	std::array<char, BIG_INFO_STRING> namesBuf{};
	std::array<int, kMaxPaks> checksums{};
	std::array<unsigned int, kMaxPaks> buildTimes{};
	const int count = FS_GetLoadedNonBasePaks(
		namesBuf.data(), static_cast<int>( namesBuf.size() ),
		checksums.data(), buildTimes.data(), kMaxPaks );
	std::istringstream iss( namesBuf.data() );
	std::string name;
	int idx = 0;
	while ( iss >> name && idx < count ) {
		fnql::dl::PakVersionSnapshot snap;
		snap.name = fnql::dl::NormalizePakName( name );
		snap.checksum = checksums[idx];
		snap.dosDate = buildTimes[idx];
		snap.present = true;
		result.push_back( std::move( snap ) );
		++idx;
	}
	return result;
}

std::vector<fnql::dl::PakVersionSnapshot> CollectServerPakSnapshots() {
	std::vector<fnql::dl::PakVersionSnapshot> result;
	constexpr int kMaxPaks = 256;
	std::array<char, BIG_INFO_STRING> namesBuf{};
	std::array<int, kMaxPaks> checksums{};
	const int count = FS_GetServerReferencedPaks(
		namesBuf.data(), static_cast<int>( namesBuf.size() ),
		checksums.data(), kMaxPaks );

	std::vector<unsigned int> serverTimes;
	if ( clc.sv_referencedPakTimes[0] ) {
		std::istringstream tsStream( clc.sv_referencedPakTimes );
		std::string hexTok;
		while ( tsStream >> hexTok ) {
			serverTimes.push_back( static_cast<unsigned int>( std::strtoul( hexTok.c_str(), nullptr, 16 ) ) );
		}
	}

	std::istringstream iss( namesBuf.data() );
	std::string name;
	int idx = 0;
	while ( iss >> name && idx < count ) {
		fnql::dl::PakVersionSnapshot snap;
		snap.name = fnql::dl::NormalizePakName( name );
		snap.checksum = checksums[idx];
		snap.dosDate = ( static_cast<std::size_t>( idx ) < serverTimes.size() ) ? serverTimes[idx] : 0u;
		snap.present = true;
		result.push_back( std::move( snap ) );
		++idx;
	}
	return result;
}

size_t AppendToMemoryBufferCallback( void *buffer, size_t size, size_t nmemb, void *userdata ) {
	const size_t bytes = size * nmemb;
	auto *out = static_cast<std::string *>( userdata );
	if ( !out || out->size() + bytes > kMaxMemoryFetchBytes ) {
		return 0;
	}
	out->append( static_cast<const char *>( buffer ), bytes );
	return bytes;
}

void ConfigureCommonCurlEasyOptions( CURL *easy, const char *url, const char *referer ) {
	if ( com_developer && com_developer->integer ) {
		qcurl_easy_setopt( easy, CURLOPT_VERBOSE, 1L );
	}
	qcurl_easy_setopt( easy, CURLOPT_URL, url );
	qcurl_easy_setopt( easy, CURLOPT_TRANSFERTEXT, 0L );
	if ( referer && *referer ) {
		qcurl_easy_setopt( easy, CURLOPT_REFERER, referer );
	}
	qcurl_easy_setopt( easy, CURLOPT_USERAGENT, Q3_VERSION );
	qcurl_easy_setopt( easy, CURLOPT_FAILONERROR, 1L );
	qcurl_easy_setopt( easy, CURLOPT_FOLLOWLOCATION, 1L );
	qcurl_easy_setopt( easy, CURLOPT_MAXREDIRS, 10L );
	qcurl_easy_setopt( easy, CURLOPT_CONNECTTIMEOUT, 15L );
	qcurl_easy_setopt( easy, CURLOPT_LOW_SPEED_LIMIT, 1024L );
	qcurl_easy_setopt( easy, CURLOPT_LOW_SPEED_TIME, 20L );
#if CURL_AT_LEAST_VERSION(7, 85, 0)
	qcurl_easy_setopt( easy, CURLOPT_PROTOCOLS_STR, ALLOWED_PROTOCOLS_STR );
#else
	qcurl_easy_setopt( easy, CURLOPT_PROTOCOLS, ALLOWED_PROTOCOLS );
#endif
#ifdef CURL_MAX_READ_SIZE
	qcurl_easy_setopt( easy, CURLOPT_BUFFERSIZE, CURL_MAX_READ_SIZE );
#endif
}

struct MirrorDownloadState {
	enum class Phase : std::uint8_t {
		Idle,
		ResolveFolders,
		ResolveManifest,
		DownloadFile
	};

	bool active = false;
	bool legacySingleUrl = false;
	Phase phase = Phase::Idle;

	std::string localName;
	std::string remoteName;
	int expectedChecksum = 0;
	std::vector<std::string> mirrors;
	std::string explicitManifestUrl;
	bool canFallbackToUdp = false;

	// Folder resolution state
	std::vector<std::string> pendingFolderIds;
	std::vector<std::string> currentFolderListingUrls;
	std::size_t currentFolderListingIdx = 0;

	// Manifest resolution state
	std::vector<std::string> manifestUrls;
	std::size_t manifestIdx = 0;

	// File candidate state
	std::vector<std::string> fileUrls;
	std::size_t fileUrlIdx = 0;
	int confirmRedirects = 0;

	// Transfer buffer
	std::string memoryBuffer;
	bool probeFailedSignature = false;
	bool serverOutdatedHint = false;
	std::int32_t lastMismatchChecksum = 0;
	std::uint32_t lastMismatchDosDate = 0;

	void Reset() {
		active = false;
		legacySingleUrl = false;
		phase = Phase::Idle;
		localName.clear();
		remoteName.clear();
		expectedChecksum = 0;
		mirrors.clear();
		explicitManifestUrl.clear();
		canFallbackToUdp = false;
		pendingFolderIds.clear();
		currentFolderListingUrls.clear();
		currentFolderListingIdx = 0;
		manifestUrls.clear();
		manifestIdx = 0;
		fileUrls.clear();
		fileUrlIdx = 0;
		confirmRedirects = 0;
		memoryBuffer.clear();
		probeFailedSignature = false;
		serverOutdatedHint = false;
		lastMismatchChecksum = 0;
		lastMismatchDosDate = 0;
	}
};

MirrorDownloadState gMirrorDl;

// Background non-blocking pak sync & cl_syncpaks state
struct BgSyncState {
	enum class Phase : std::uint8_t {
		Idle,
		ResolveFolders,
		ResolveManifest,
		DownloadFiles
	};

	bool active = false;
	bool verbose = false;
	bool downloadOutdated = false;
	Phase phase = Phase::Idle;

	CURLM *multi = nullptr;
	CURL *easy = nullptr;
	std::string currentUrl;
	std::string memoryBuffer;

	std::vector<std::string> mirrors;
	std::string explicitManifestUrl;
	std::vector<std::string> pendingFolderIds;
	std::vector<std::string> currentFolderListingUrls;
	std::size_t currentFolderListingIdx = 0;
	std::vector<std::string> manifestUrls;
	std::size_t manifestIdx = 0;

	// For cl_syncpaks sequential downloads
	struct PendingFile {
		std::string remoteName;
		std::string localName;
		std::int32_t expectedChecksum = 0;
		bool replaceOutdated = false;
	};
	std::vector<PendingFile> queue;
	std::size_t queueIdx = 0;
	std::vector<std::string> fileUrls;
	std::size_t fileUrlIdx = 0;
	int confirmRedirects = 0;
	fileHandle_t fHandle = FS_INVALID_HANDLE;
	std::string tempRelPath;
	bool streamingToDisk = false;
	bool anyUpdated = false;
	int updatedCount = 0;

	void CleanupTransfer() {
		if ( multi && easy ) {
			qcurl_multi_remove_handle( multi, easy );
		}
		if ( easy ) {
			qcurl_easy_cleanup( easy );
			easy = nullptr;
		}
		if ( fHandle != FS_INVALID_HANDLE ) {
			CloseFile( fHandle );
			fHandle = FS_INVALID_HANDLE;
		}
		if ( !tempRelPath.empty() ) {
			FS_SV_HomeRemove( tempRelPath.c_str() );
			tempRelPath.clear();
		}
		memoryBuffer.clear();
		streamingToDisk = false;
	}

	void Reset() {
		CleanupTransfer();
		if ( multi ) {
			qcurl_multi_cleanup( multi );
			multi = nullptr;
		}
		active = false;
		verbose = false;
		downloadOutdated = false;
		phase = Phase::Idle;
		currentUrl.clear();
		mirrors.clear();
		explicitManifestUrl.clear();
		pendingFolderIds.clear();
		currentFolderListingUrls.clear();
		currentFolderListingIdx = 0;
		manifestUrls.clear();
		manifestIdx = 0;
		queue.clear();
		queueIdx = 0;
		fileUrls.clear();
		fileUrlIdx = 0;
		confirmRedirects = 0;
		anyUpdated = false;
		updatedCount = 0;
	}
};

BgSyncState gBgSync;

void EnqueueFolderIfUncached( std::vector<std::string> &pending, std::string_view folderId ) {
	if ( folderId.empty() ) {
		return;
	}
	const std::string id( folderId );
	if ( gDriveFolderCache.find( id ) != gDriveFolderCache.end() ) {
		return;
	}
	if ( std::find( pending.begin(), pending.end(), id ) == pending.end() ) {
		pending.push_back( id );
	}
}

void QueueSubfolderIfMatched(
	const std::vector<fnql::dl::DriveEntry> &entries,
	std::string_view remoteName,
	std::vector<std::string> &pending ) {
	const std::size_t slash = remoteName.find( '/' );
	if ( slash == std::string_view::npos ) {
		return;
	}
	const std::string_view gameDir = remoteName.substr( 0, slash );
	for ( const fnql::dl::DriveEntry &e : entries ) {
		if ( e.isFolder && Q_stricmpn( e.name.c_str(), gameDir.data(), static_cast<int>( gameDir.size() ) ) == 0 &&
			e.name.size() == gameDir.size() ) {
			EnqueueFolderIfUncached( pending, e.id );
		}
	}
}

} // namespace

#ifdef USE_CURL_DLOPEN

char* (*qcurl_version)(void) = nullptr;

CURL* (*qcurl_easy_init)(void) = nullptr;
CURLcode (*qcurl_easy_setopt)(CURL *curl, CURLoption option, ...) = nullptr;
CURLcode (*qcurl_easy_perform)(CURL *curl) = nullptr;
void (*qcurl_easy_cleanup)(CURL *curl) = nullptr;
CURLcode (*qcurl_easy_getinfo)(CURL *curl, CURLINFO info, ...) = nullptr;
CURL* (*qcurl_easy_duphandle)(CURL *curl) = nullptr;
void (*qcurl_easy_reset)(CURL *curl) = nullptr;
const char *(*qcurl_easy_strerror)(CURLcode) = nullptr;

CURLM* (*qcurl_multi_init)(void) = nullptr;
CURLMcode (*qcurl_multi_add_handle)(CURLM *multi_handle,
                                                CURL *curl_handle) = nullptr;
CURLMcode (*qcurl_multi_remove_handle)(CURLM *multi_handle,
                                                CURL *curl_handle) = nullptr;
CURLMcode (*qcurl_multi_fdset)(CURLM *multi_handle,
                                                fd_set *read_fd_set,
                                                fd_set *write_fd_set,
                                                fd_set *exc_fd_set,
                                                int *max_fd) = nullptr;
CURLMcode (*qcurl_multi_perform)(CURLM *multi_handle,
                                                int *running_handles) = nullptr;
CURLMcode (*qcurl_multi_cleanup)(CURLM *multi_handle) = nullptr;
CURLMsg *(*qcurl_multi_info_read)(CURLM *multi_handle,
                                                int *msgs_in_queue) = nullptr;
const char *(*qcurl_multi_strerror)(CURLMcode) = nullptr;

static void *cURLLib = nullptr;

/*
=================
GPA
=================
*/
template <typename Fn>
static Fn GPA(const char *str)
{
	void *rv;

	rv = Sys_LoadFunction(cURLLib, str);
	if(!rv)
	{
		Com_Printf("Can't load symbol %s\n", str);
		clc.cURLEnabled = qfalse;
		return nullptr;
	}
	else
	{
		Com_DPrintf("Loaded symbol %s (0x%p)\n", str, rv);
		return reinterpret_cast<Fn>(rv);
	}
}

template <typename Fn>
static Fn LoadDownloadCurlFunction( download_t *dl, const char *name )
{
	return reinterpret_cast<Fn>( Sys_LoadFunction( dl->func.lib, name ) );
}
#endif /* USE_CURL_DLOPEN */

/*
=================
CL_cURL_Init
=================
*/
qboolean CL_cURL_Init( void )
{
#ifdef USE_CURL_DLOPEN
	if(cURLLib)
		return qtrue;


	Com_Printf("Loading \"%s\"...", cl_cURLLib->string);
	if( (cURLLib = Sys_LoadLibrary(cl_cURLLib->string)) == nullptr )
	{
#ifdef _WIN32
		return qfalse;
#else
		std::array<char, 1024> fn;

		Q_strncpyz( fn.data(), Sys_Pwd(), static_cast<int>( fn.size() ) );
		strncat( fn.data(), "/", fn.size() - strlen( fn.data() ) - 1 );
		strncat( fn.data(), cl_cURLLib->string, fn.size() - strlen( fn.data() ) - 1 );

		if((cURLLib = Sys_LoadLibrary(fn.data())) == nullptr)
		{
#ifdef ALTERNATE_CURL_LIB
			// On some linux distributions there is no libcurl.so.3, but only libcurl.so.4. That one works too.
			if( (cURLLib = Sys_LoadLibrary(ALTERNATE_CURL_LIB)) == nullptr )
			{
				return qfalse;
			}
#else
			return qfalse;
#endif
		}
#endif /* _WIN32 */
	}

	clc.cURLEnabled = qtrue;

	qcurl_version = GPA<decltype(qcurl_version)>("curl_version");

	qcurl_easy_init = GPA<decltype(qcurl_easy_init)>("curl_easy_init");
	qcurl_easy_setopt = GPA<decltype(qcurl_easy_setopt)>("curl_easy_setopt");
	qcurl_easy_perform = GPA<decltype(qcurl_easy_perform)>("curl_easy_perform");
	qcurl_easy_cleanup = GPA<decltype(qcurl_easy_cleanup)>("curl_easy_cleanup");
	qcurl_easy_getinfo = GPA<decltype(qcurl_easy_getinfo)>("curl_easy_getinfo");
	qcurl_easy_duphandle = GPA<decltype(qcurl_easy_duphandle)>("curl_easy_duphandle");
	qcurl_easy_reset = GPA<decltype(qcurl_easy_reset)>("curl_easy_reset");
	qcurl_easy_strerror = GPA<decltype(qcurl_easy_strerror)>("curl_easy_strerror");
	
	qcurl_multi_init = GPA<decltype(qcurl_multi_init)>("curl_multi_init");
	qcurl_multi_add_handle = GPA<decltype(qcurl_multi_add_handle)>("curl_multi_add_handle");
	qcurl_multi_remove_handle = GPA<decltype(qcurl_multi_remove_handle)>("curl_multi_remove_handle");
	qcurl_multi_fdset = GPA<decltype(qcurl_multi_fdset)>("curl_multi_fdset");
	qcurl_multi_perform = GPA<decltype(qcurl_multi_perform)>("curl_multi_perform");
	qcurl_multi_cleanup = GPA<decltype(qcurl_multi_cleanup)>("curl_multi_cleanup");
	qcurl_multi_info_read = GPA<decltype(qcurl_multi_info_read)>("curl_multi_info_read");
	qcurl_multi_strerror = GPA<decltype(qcurl_multi_strerror)>("curl_multi_strerror");

	if(!clc.cURLEnabled)
	{
		CL_cURL_Shutdown();
		Com_Printf("FAIL One or more symbols not found\n");
		return qfalse;
	}
	Com_Printf("OK\n");

	return qtrue;
#else
	clc.cURLEnabled = qtrue;
	return qtrue;
#endif /* USE_CURL_DLOPEN */
}

/*
=================
CL_cURL_Shutdown
=================
*/
void CL_cURL_Shutdown( void )
{
	CL_cURL_Cleanup();
#ifdef USE_CURL_DLOPEN
	if(cURLLib)
	{
		Sys_UnloadLibrary(cURLLib);
		cURLLib = nullptr;
	}
	qcurl_version = nullptr;

	qcurl_easy_init = nullptr;
	qcurl_easy_setopt = nullptr;
	qcurl_easy_perform = nullptr;
	qcurl_easy_cleanup = nullptr;
	qcurl_easy_getinfo = nullptr;
	qcurl_easy_duphandle = nullptr;
	qcurl_easy_reset = nullptr;
	qcurl_easy_strerror = nullptr;

	qcurl_multi_init = nullptr;
	qcurl_multi_add_handle = nullptr;
	qcurl_multi_remove_handle = nullptr;
	qcurl_multi_fdset = nullptr;
	qcurl_multi_perform = nullptr;
	qcurl_multi_cleanup = nullptr;
	qcurl_multi_info_read = nullptr;
	qcurl_multi_strerror = nullptr;
#endif /* USE_CURL_DLOPEN */
}

void CL_cURL_Cleanup()
{
	if ( clc.download != FS_INVALID_HANDLE ) {
		CloseFile( clc.download );
	}
	if(clc.downloadCURLM) {
		CURLMcode result;

		if(clc.downloadCURL) {
			result = qcurl_multi_remove_handle(clc.downloadCURLM,
				clc.downloadCURL);
			if(result != CURLM_OK) {
				Com_DPrintf("qcurl_multi_remove_handle failed: %s\n", qcurl_multi_strerror(result));
			}
			qcurl_easy_cleanup(clc.downloadCURL);
		}
		result = qcurl_multi_cleanup(clc.downloadCURLM);
		if(result != CURLM_OK) {
			Com_DPrintf("CL_cURL_Cleanup: qcurl_multi_cleanup failed: %s\n", qcurl_multi_strerror(result));
		}
		clc.downloadCURLM = nullptr;
		clc.downloadCURL = nullptr;
	}
	else if(clc.downloadCURL) {
		qcurl_easy_cleanup(clc.downloadCURL);
		clc.downloadCURL = nullptr;
	}
	if ( clc.downloadTempName[0] ) {
		FS_SV_HomeRemove( clc.downloadTempName );
	}
	gMirrorDl.Reset();
}

void CL_cURL_ResetMirrorCache( void )
{
	gDriveFolderCache.clear();
	gCachedManifest = fnql::dl::PakManifest{};
	gManifestFetched = false;
	gManifestValid = false;
	gManifestCacheKey.clear();
}

#if CURL_AT_LEAST_VERSION(7, 32, 0)
static int CL_cURL_CallbackProgress( void *dummy, curl_off_t dltotal, curl_off_t dlnow,
	curl_off_t ultotal, curl_off_t ulnow )
#else
static int CL_cURL_CallbackProgress( void *dummy, double dltotal, double dlnow,
	double ultotal, double ulnow )
#endif
{
	if ( gMirrorDl.active && gMirrorDl.phase != MirrorDownloadState::Phase::DownloadFile ) {
		return 0;
	}
	clc.downloadSize = static_cast<int>( dltotal );
	Cvar_SetIntegerValue( "cl_downloadSize", clc.downloadSize );
	clc.downloadCount = static_cast<int>( dlnow );
	Cvar_SetIntegerValue( "cl_downloadCount", clc.downloadCount );
	return 0;
}


static size_t CL_cURL_CallbackWrite( void *buffer, size_t size, size_t nmemb, void *stream )
{
	const size_t bytes = size * nmemb;

	if ( gMirrorDl.active ) {
		if ( gMirrorDl.phase != MirrorDownloadState::Phase::DownloadFile ) {
			return AppendToMemoryBufferCallback( buffer, size, nmemb, &gMirrorDl.memoryBuffer );
		}

		if ( clc.download == FS_INVALID_HANDLE ) {
			if ( gMirrorDl.probeFailedSignature ) {
				if ( gMirrorDl.memoryBuffer.size() + bytes > kMaxProbeHtmlBytes ) {
					return 0;
				}
				gMirrorDl.memoryBuffer.append( static_cast<const char *>( buffer ), bytes );
				return bytes;
			}

			gMirrorDl.memoryBuffer.append( static_cast<const char *>( buffer ), bytes );
			if ( gMirrorDl.memoryBuffer.size() < 22 ) {
				return bytes;
			}

			if ( !CL_ValidPakSignature( reinterpret_cast<const byte *>( gMirrorDl.memoryBuffer.data() ),
				static_cast<int>( gMirrorDl.memoryBuffer.size() ) ) ) {
				// Not a PK3/PAK header; keep buffering up to kMaxProbeHtmlBytes so we can inspect
				// Google Drive virus-scan HTML or Git LFS pointers when transfer ends.
				gMirrorDl.probeFailedSignature = true;
				if ( gMirrorDl.memoryBuffer.size() > kMaxProbeHtmlBytes ) {
					return 0;
				}
				return bytes;
			}

			clc.download = FS_SV_FOpenFileWrite( clc.downloadTempName );
			if ( clc.download == FS_INVALID_HANDLE ) {
				Com_Error( ERR_DROP, "CL_cURL_CallbackWrite: failed to open %s for writing",
					clc.downloadTempName );
				return static_cast<size_t>( -1 );
			}
			FileWrite( clc.download, gMirrorDl.memoryBuffer.data(), gMirrorDl.memoryBuffer.size() );
			gMirrorDl.memoryBuffer.clear();
			return bytes;
		}

		FileWrite( static_cast<fileHandle_t *>( stream )[0], buffer, bytes );
		return bytes;
	}

	if ( clc.download == FS_INVALID_HANDLE ) {
		if ( !CL_ValidPakSignature( static_cast<const byte *>( buffer ), static_cast<int>( bytes ) ) ) {
			Com_Error( ERR_DROP, "CL_cURL_CallbackWrite: invalid pak signature for %s", 
				clc.downloadName );
			return static_cast<size_t>( -1 );
		}
		clc.download = FS_SV_FOpenFileWrite( clc.downloadTempName );
		if ( clc.download == FS_INVALID_HANDLE ) {
			Com_Error( ERR_DROP, "CL_cURL_CallbackWrite: failed to open %s for writing", 
				clc.downloadTempName );
			return static_cast<size_t>( -1 );
		}
	}

	FileWrite( static_cast<fileHandle_t *>( stream )[0], buffer, bytes );
	return bytes;
}


static CURLcode qcurl_easy_setopt_warn(CURL *curl, int optionRaw, ...)
{
	CURLcode result;
	const CURLoption option = static_cast<CURLoption>( optionRaw );

	va_list argp;
	va_start(argp, optionRaw);

	if(option < CURLOPTTYPE_OBJECTPOINT) {
		long longValue = va_arg(argp, long);
		result = qcurl_easy_setopt(curl, option, longValue);
	} else if(option < CURLOPTTYPE_OFF_T) {
		void *pointerValue = va_arg(argp, void *);
		result = qcurl_easy_setopt(curl, option, pointerValue);
	} else {
		curl_off_t offsetValue = va_arg(argp, curl_off_t);
		result = qcurl_easy_setopt(curl, option, offsetValue);
	}

	if(result != CURLE_OK) {
		Com_DPrintf("qcurl_easy_setopt failed: %s\n", qcurl_easy_strerror(result));
	}
	va_end(argp);

	return result;
}

static void CL_cURL_CloseDownload( void ) 
{
	CloseFile( clc.download );
}

static bool CL_cURL_AttachEasyHandle( const char *url, bool isFileTransfer ) {
	if ( clc.downloadCURL ) {
		if ( clc.downloadCURLM ) {
			qcurl_multi_remove_handle( clc.downloadCURLM, clc.downloadCURL );
		}
		qcurl_easy_cleanup( clc.downloadCURL );
		clc.downloadCURL = nullptr;
	}
	if ( !clc.downloadCURLM ) {
		clc.downloadCURLM = qcurl_multi_init();
		if ( !clc.downloadCURLM ) {
			Com_Error( ERR_DROP, "CL_cURL_BeginDownload: qcurl_multi_init() failed" );
			return false;
		}
	}

	clc.downloadCURL = qcurl_easy_init();
	if ( !clc.downloadCURL ) {
		Com_Error( ERR_DROP, "CL_cURL_BeginDownload: qcurl_easy_init() failed" );
		return false;
	}

	Q_strncpyz( clc.downloadURL, url, sizeof( clc.downloadURL ) );
	gMirrorDl.memoryBuffer.clear();
	gMirrorDl.probeFailedSignature = false;

	const char *referer = va( "ioQ3://%s", NET_AdrToString( &clc.serverAddress ) );
	ConfigureCommonCurlEasyOptions( clc.downloadCURL, clc.downloadURL, referer );
	qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_WRITEFUNCTION, CL_cURL_CallbackWrite );
	qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_WRITEDATA, &clc.download );
	if ( isFileTransfer ) {
		qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_NOPROGRESS, 0 );
#if CURL_AT_LEAST_VERSION(7, 32, 0)
		qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_XFERINFOFUNCTION, CL_cURL_CallbackProgress );
		qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_XFERINFODATA, nullptr );
#else
		qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_PROGRESSFUNCTION, CL_cURL_CallbackProgress );
		qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_PROGRESSDATA, nullptr );
#endif
	} else {
		qcurl_easy_setopt_warn( clc.downloadCURL, CURLOPT_NOPROGRESS, 1 );
	}

	const CURLMcode result = qcurl_multi_add_handle( clc.downloadCURLM, clc.downloadCURL );
	if ( result != CURLM_OK ) {
		qcurl_easy_cleanup( clc.downloadCURL );
		clc.downloadCURL = nullptr;
		Com_Error( ERR_DROP, "CL_cURL_BeginDownload: qcurl_multi_add_handle() failed: %s",
			qcurl_multi_strerror( result ) );
		return false;
	}
	return true;
}

static void CL_cURL_DisconnectForTransferIfNeeded( void ) {
	if ( !( clc.sv_allowDownload & DLF_NO_DISCONNECT ) && !clc.cURLDisconnected ) {
		CL_AddReliableCommand( "disconnect", qtrue );
		CL_WritePacket( 2 );
		clc.cURLDisconnected = qtrue;
	}
}

static bool CL_cURL_StartNextMirrorStep( void ) {
	while ( true ) {
		if ( gMirrorDl.phase == MirrorDownloadState::Phase::ResolveFolders ) {
			if ( !gMirrorDl.currentFolderListingUrls.empty() &&
				gMirrorDl.currentFolderListingIdx < gMirrorDl.currentFolderListingUrls.size() ) {
				const std::string &url = gMirrorDl.currentFolderListingUrls[gMirrorDl.currentFolderListingIdx++];
				Com_DPrintf( "Resolving Google Drive folder: %s\n", url.c_str() );
				return CL_cURL_AttachEasyHandle( url.c_str(), false );
			}
			if ( !gMirrorDl.pendingFolderIds.empty() ) {
				const std::string folderId = gMirrorDl.pendingFolderIds.front();
				gMirrorDl.pendingFolderIds.erase( gMirrorDl.pendingFolderIds.begin() );
				gMirrorDl.currentFolderListingUrls = fnql::dl::BuildGoogleDriveFolderListingUrls( folderId );
				gMirrorDl.currentFolderListingIdx = 0;
				continue;
			}
			// Done resolving folders -> move to manifest resolution if not yet cached.
			const std::string manifestKey = gMirrorDl.explicitManifestUrl + "|" +
				( gMirrorDl.mirrors.empty() ? std::string() : gMirrorDl.mirrors.front() );
			if ( !gManifestFetched || gManifestCacheKey != manifestKey ) {
				gManifestCacheKey = manifestKey;
				gManifestFetched = true;
				gManifestValid = false;
				gMirrorDl.manifestUrls = fnql::dl::BuildManifestCandidateUrls(
					gMirrorDl.explicitManifestUrl, gMirrorDl.mirrors, gDriveFolderCache );
				gMirrorDl.manifestIdx = 0;
				gMirrorDl.phase = MirrorDownloadState::Phase::ResolveManifest;
				continue;
			}
			gMirrorDl.phase = MirrorDownloadState::Phase::DownloadFile;
			gMirrorDl.fileUrls.clear();
		}

		if ( gMirrorDl.phase == MirrorDownloadState::Phase::ResolveManifest ) {
			if ( gMirrorDl.manifestIdx < gMirrorDl.manifestUrls.size() ) {
				const std::string &url = gMirrorDl.manifestUrls[gMirrorDl.manifestIdx++];
				Com_DPrintf( "Checking pak manifest: %s\n", url.c_str() );
				return CL_cURL_AttachEasyHandle( url.c_str(), false );
			}
			gMirrorDl.phase = MirrorDownloadState::Phase::DownloadFile;
			gMirrorDl.fileUrls.clear();
		}

		if ( gMirrorDl.phase == MirrorDownloadState::Phase::DownloadFile ) {
			if ( gMirrorDl.fileUrls.empty() ) {
				const std::int32_t *expectedPtr = gMirrorDl.expectedChecksum != 0
					? &gMirrorDl.expectedChecksum : nullptr;
				if ( gManifestValid ) {
					if ( const fnql::dl::ManifestPakEntry *entry =
						fnql::dl::FindManifestPak( gCachedManifest, gMirrorDl.remoteName ) ) {
						if ( expectedPtr && entry->hasChecksum && entry->checksum != *expectedPtr ) {
							gMirrorDl.serverOutdatedHint = true;
							gMirrorDl.lastMismatchChecksum = entry->checksum;
							gMirrorDl.lastMismatchDosDate = entry->dosDate;
							Com_Printf( S_COLOR_YELLOW
								"WARNING: Server pak '%s' (0x%08x) differs from mirror manifest (0x%08x, built %s) - server may be outdated.\n",
								gMirrorDl.remoteName.c_str(),
								static_cast<unsigned int>( *expectedPtr ),
								static_cast<unsigned int>( entry->checksum ),
								fnql::dl::FormatDosDate( entry->dosDate ).c_str() );
							if ( !clc.cURLDisconnected && cls.state >= CA_CONNECTED && !clc.demoplaying &&
								clc.netchan.remoteAddress.type != NA_LOOPBACK ) {
								CL_AddReliableCommand( va( "pakstatus server_outdated %s 0x%08x 0x%08x",
									gMirrorDl.remoteName.c_str(),
									static_cast<unsigned int>( *expectedPtr ),
									static_cast<unsigned int>( entry->checksum ) ), qfalse );
							}
						}
					}
				}

				if ( gMirrorDl.legacySingleUrl && !gMirrorDl.mirrors.empty() ) {
					gMirrorDl.fileUrls = gMirrorDl.mirrors;
				} else {
					gMirrorDl.fileUrls = fnql::dl::BuildCandidateUrlsForFile(
						gMirrorDl.remoteName,
						gMirrorDl.mirrors,
						gDriveFolderCache,
						gManifestValid ? &gCachedManifest : nullptr,
						expectedPtr );
				}
				gMirrorDl.fileUrlIdx = 0;
				gMirrorDl.confirmRedirects = 0;
			}

			if ( gMirrorDl.fileUrlIdx < gMirrorDl.fileUrls.size() ) {
				CL_cURL_DisconnectForTransferIfNeeded();
				const std::string &url = gMirrorDl.fileUrls[gMirrorDl.fileUrlIdx++];
				Com_Printf( "URL: %s\n", url.c_str() );
				clc.downloadBlock = 0;
				clc.downloadCount = 0;
				return CL_cURL_AttachEasyHandle( url.c_str(), true );
			}

			return false;
		}

		return false;
	}
}

void CL_cURL_BeginDownload( const char *localName, const char *remoteURL )
{
	clc.cURLUsed = qtrue;
	Com_DPrintf("***** CL_cURL_BeginDownload *****\n"
		"Localname: %s\n"
		"RemoteURL: %s\n"
		"****************************\n", localName, remoteURL);
	CL_cURL_Cleanup();
	Q_strncpyz( clc.downloadURL, remoteURL, sizeof( clc.downloadURL ) );
	Q_strncpyz( clc.downloadName, localName, sizeof( clc.downloadName ) );
	Com_sprintf( clc.downloadTempName, sizeof( clc.downloadTempName ), "%s.tmp", localName );

	Cvar_Set( "cl_downloadName", localName );
	Cvar_Set( "cl_downloadSize", "0" );
	Cvar_Set( "cl_downloadCount", "0" );
	Cvar_SetIntegerValue( "cl_downloadTime", cls.realtime );

	CL_cURL_CloseDownload();
	clc.downloadBlock = 0;
	clc.downloadCount = 0;

	gMirrorDl.Reset();
	gMirrorDl.active = true;
	gMirrorDl.legacySingleUrl = true;
	gMirrorDl.phase = MirrorDownloadState::Phase::DownloadFile;
	gMirrorDl.localName = localName;
	gMirrorDl.remoteName = localName;
	gMirrorDl.mirrors.push_back( remoteURL );
	gMirrorDl.fileUrls.push_back( remoteURL );

	if ( !CL_cURL_StartNextMirrorStep() ) {
		Com_Error( ERR_DROP, "CL_cURL_BeginDownload: failed to start download for %s", remoteURL );
	}
}

void CL_cURL_BeginMirrorDownload(
	const char *localName,
	const char *remoteName,
	const char *mirrorList,
	const char *manifestUrl,
	int expectedChecksum )
{
	clc.cURLUsed = qtrue;
	CL_cURL_Cleanup();
	Q_strncpyz( clc.downloadName, localName, sizeof( clc.downloadName ) );
	Com_sprintf( clc.downloadTempName, sizeof( clc.downloadTempName ), "%s.tmp", localName );
	clc.downloadURL[0] = '\0';

	Cvar_Set( "cl_downloadName", localName );
	Cvar_Set( "cl_downloadSize", "0" );
	Cvar_Set( "cl_downloadCount", "0" );
	Cvar_SetIntegerValue( "cl_downloadTime", cls.realtime );

	CL_cURL_CloseDownload();
	clc.downloadBlock = 0;
	clc.downloadCount = 0;

	gMirrorDl.Reset();
	gMirrorDl.active = true;
	gMirrorDl.localName = localName ? localName : "";
	gMirrorDl.remoteName = remoteName ? remoteName : "";
	gMirrorDl.expectedChecksum = expectedChecksum;
	gMirrorDl.mirrors = fnql::dl::ParseMirrorList( mirrorList ? mirrorList : "" );
	gMirrorDl.explicitManifestUrl = manifestUrl ? manifestUrl : "";
	gMirrorDl.canFallbackToUdp = !( cl_allowDownload->integer & DLF_NO_UDP ) &&
		!( clc.sv_allowDownload & DLF_NO_UDP );

	for ( const std::string &m : gMirrorDl.mirrors ) {
		const fnql::dl::MirrorSource src = fnql::dl::ClassifyMirrorSource( m );
		if ( src.kind == fnql::dl::SourceKind::GoogleDriveFolder ) {
			EnqueueFolderIfUncached( gMirrorDl.pendingFolderIds, src.driveId );
		} else if ( src.kind == fnql::dl::SourceKind::ManifestJson && gMirrorDl.explicitManifestUrl.empty() ) {
			gMirrorDl.explicitManifestUrl = m;
		}
	}

	gMirrorDl.phase = MirrorDownloadState::Phase::ResolveFolders;
	if ( !CL_cURL_StartNextMirrorStep() ) {
		const std::string savedLocal = gMirrorDl.localName;
		const std::string savedRemote = gMirrorDl.remoteName;
		const bool udpAllowed = gMirrorDl.canFallbackToUdp && !clc.cURLDisconnected;
		CL_cURL_Cleanup();
		clc.cURLUsed = qfalse;
		if ( udpAllowed ) {
			Com_Printf( S_COLOR_YELLOW "No mirror URLs available for %s, falling back to UDP...\n",
				savedRemote.c_str() );
			CL_BeginUdpDownload( savedLocal.c_str(), savedRemote.c_str() );
			return;
		}
		Com_Error( ERR_DROP, "No valid mirror URLs found for '%s'", savedRemote.c_str() );
	}
}


void CL_cURL_PerformDownload( void )
{
	CURLMcode res;
	CURLMsg *msg;
	int c;
	int i = 0;

	res = qcurl_multi_perform(clc.downloadCURLM, &c);
	while(res == CURLM_CALL_MULTI_PERFORM && i < 100) {
		res = qcurl_multi_perform(clc.downloadCURLM, &c);
		i++;
	}
	if(res == CURLM_CALL_MULTI_PERFORM)
		return;
	msg = qcurl_multi_info_read(clc.downloadCURLM, &c);
	if(msg == nullptr) {
		return;
	}

	const CURLcode transferResult = msg->data.result;
	long httpCode = 0;
	qcurl_easy_getinfo( msg->easy_handle, CURLINFO_RESPONSE_CODE, &httpCode );
	CL_cURL_CloseDownload();

	if ( !gMirrorDl.active ) {
		if ( msg->msg == CURLMSG_DONE && transferResult == CURLE_OK ) {
			FS_SV_Rename( clc.downloadTempName, clc.downloadName );
			clc.downloadRestart = qtrue;
		} else {
			Com_Error( ERR_DROP, "Download Error: %s Code: %ld URL: %s",
				qcurl_easy_strerror( transferResult ), httpCode, clc.downloadURL );
		}
		CL_NextDownload();
		return;
	}

	// State-machine handling for folder resolution, manifest fetch, and multi-mirror download
	if ( gMirrorDl.phase == MirrorDownloadState::Phase::ResolveFolders ) {
		if ( transferResult == CURLE_OK && !gMirrorDl.memoryBuffer.empty() ) {
			std::vector<fnql::dl::DriveEntry> entries =
				fnql::dl::ParseGoogleDriveFolderHtml( gMirrorDl.memoryBuffer );
			if ( !entries.empty() ) {
				// Identify which folder ID we were querying from current URL
				const fnql::dl::MirrorSource src = fnql::dl::ClassifyMirrorSource( clc.downloadURL );
				if ( !src.driveId.empty() ) {
					gDriveFolderCache[src.driveId] = entries;
					QueueSubfolderIfMatched( entries, gMirrorDl.remoteName, gMirrorDl.pendingFolderIds );
				}
				gMirrorDl.currentFolderListingUrls.clear();
				gMirrorDl.currentFolderListingIdx = 0;
			}
		}
		if ( CL_cURL_StartNextMirrorStep() ) {
			return;
		}
	} else if ( gMirrorDl.phase == MirrorDownloadState::Phase::ResolveManifest ) {
		if ( transferResult == CURLE_OK && !gMirrorDl.memoryBuffer.empty() ) {
			fnql::dl::PakManifest parsed;
			if ( fnql::dl::ParsePakManifestJson( gMirrorDl.memoryBuffer, parsed ) ) {
				gCachedManifest = std::move( parsed );
				gManifestValid = true;
				gMirrorDl.manifestIdx = gMirrorDl.manifestUrls.size();
				Com_DPrintf( "Loaded pak manifest (%u paks)\n",
					static_cast<unsigned int>( gCachedManifest.paks.size() ) );
			}
		}
		if ( CL_cURL_StartNextMirrorStep() ) {
			return;
		}
	} else if ( gMirrorDl.phase == MirrorDownloadState::Phase::DownloadFile ) {
		if ( transferResult == CURLE_OK && clc.download == FS_INVALID_HANDLE && !gMirrorDl.memoryBuffer.empty() ) {
			if ( fnql::dl::IsGitLfsPointer( gMirrorDl.memoryBuffer ) ) {
				Com_DPrintf( "Mirror %s returned a Git LFS pointer, trying next candidate...\n", clc.downloadURL );
			} else if ( gMirrorDl.confirmRedirects < 2 ) {
				const std::string confirmed = fnql::dl::ExtractGoogleDriveConfirmUrl(
					gMirrorDl.memoryBuffer, clc.downloadURL );
				if ( !confirmed.empty() ) {
					++gMirrorDl.confirmRedirects;
					gMirrorDl.fileUrls.insert(
						gMirrorDl.fileUrls.begin() + static_cast<std::ptrdiff_t>( gMirrorDl.fileUrlIdx ),
						confirmed );
				}
			}
		} else if ( transferResult == CURLE_OK && clc.download != FS_INVALID_HANDLE ) {
			// A pak file finished downloading to clc.downloadTempName: verify checksum BEFORE committing.
			bool checksumOk = true;
			if ( gMirrorDl.expectedChecksum != 0 ) {
				const char *tempOS = FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), clc.downloadTempName, nullptr );
				const int actualSum = FS_GetZipChecksum( tempOS );
				if ( actualSum != gMirrorDl.expectedChecksum ) {
					const unsigned int actualTime = FS_GetZipBuildTime( tempOS );
					checksumOk = false;
					gMirrorDl.lastMismatchChecksum = actualSum;
					gMirrorDl.lastMismatchDosDate = actualTime;
					Com_Printf( S_COLOR_YELLOW
						"Mirror '%s' served '%s' with checksum 0x%08x (built %s), server expects 0x%08x. Trying next mirror...\n",
						clc.downloadURL, gMirrorDl.remoteName.c_str(),
						static_cast<unsigned int>( actualSum ),
						fnql::dl::FormatDosDate( actualTime ).c_str(),
						static_cast<unsigned int>( gMirrorDl.expectedChecksum ) );
					FS_SV_HomeRemove( clc.downloadTempName );
				}
			}
			if ( checksumOk ) {
				FS_SV_Rename( clc.downloadTempName, clc.downloadName );
				if ( cl_dlReplaceOutdated && cl_dlReplaceOutdated->integer &&
					Q_stricmp( clc.downloadName, gMirrorDl.remoteName.c_str() ) != 0 ) {
					FS_QueuePakReplacement( clc.downloadName, gMirrorDl.remoteName.c_str() );
				}
				clc.downloadRestart = qtrue;
				gMirrorDl.Reset();
				CL_NextDownload();
				return;
			}
		} else {
			if ( clc.downloadTempName[0] ) {
				FS_SV_HomeRemove( clc.downloadTempName );
			}
			Com_Printf( S_COLOR_YELLOW "Mirror failed (%s, HTTP %ld): %s\n",
				qcurl_easy_strerror( transferResult ), httpCode, clc.downloadURL );
		}

		if ( CL_cURL_StartNextMirrorStep() ) {
			return;
		}
	}

	// All mirror candidates exhausted.
	const std::string savedLocal = gMirrorDl.localName;
	const std::string savedRemote = gMirrorDl.remoteName;
	const bool udpAllowed = gMirrorDl.canFallbackToUdp && !clc.cURLDisconnected;
	const bool serverOutdated = gMirrorDl.serverOutdatedHint;
	const std::int32_t mismatchCrc = gMirrorDl.lastMismatchChecksum;
	const int expectedCrc = gMirrorDl.expectedChecksum;
	const std::string lastUrl = clc.downloadURL;

	CL_cURL_Cleanup();
	clc.cURLUsed = qfalse;

	if ( udpAllowed ) {
		Com_Printf( S_COLOR_YELLOW "All HTTP mirrors failed for '%s', falling back to UDP download...\n",
			savedRemote.c_str() );
		CL_BeginUdpDownload( savedLocal.c_str(), savedRemote.c_str() );
		return;
	}

	if ( serverOutdated || ( mismatchCrc != 0 && expectedCrc != 0 ) ) {
		Com_Error( ERR_DROP,
			"Pak version mismatch for '%s': server expects 0x%08x, mirror has 0x%08x. "
			"Server or mirror pak is outdated.",
			savedRemote.c_str(),
			static_cast<unsigned int>( expectedCrc ),
			static_cast<unsigned int>( mismatchCrc ) );
	} else {
		Com_Error( ERR_DROP, "Download Error: %s Code: %ld URL: %s",
			qcurl_easy_strerror( transferResult ), httpCode, lastUrl.c_str() );
	}
}


/*
==================================

Common CURL downloading functions

==================================
*/


/*
==================================
stristr

case-insensitive sub-string search
==================================
*/
static const char* stristr( const char *source, const char *target )
{
	const char *p0, *p1, *p2, *pn;
	char c1, c2;

	if ( *target == '\0' )
	{
		return source;
	}

	pn = source;
	p1 = source;
	p2 = target;

	while ( *++p2 )
	{
		pn++;
	}

	while ( *pn != '\0' ) 
	{

		p0 = p1;
		p2 = target;

		while ( (c1 = *p1) != '\0' && (c2 = *p2) != '\0' )
		{
				if ( c1 <= 'Z' && c1 >= 'A' )
					c1 += ('a' - 'A');

				if ( c2 <= 'Z' && c2 >= 'A' )
					c2 += ('a' - 'A');

				if ( c1 != c2 )
				{
					break;
				}

				p1++;
				p2++;
		}

		if ( *p2 == '\0' )
		{
			return p0;
		}

		p1 = p0 + 1;
		pn++;
	}

	return nullptr;
}


/*
==================================
replace1
==================================
*/
static int replace1( const char src, const char dst, char *str )
{
	int count;

	if ( !str ) 
		return 0;

	count = 0;

	while ( *str != '\0' )
	{
		if ( *str == src )
		{
			*str = dst;
			count++;
		}
		str++;
	}

	return count;
}

static const char *Com_DL_GetPackExtension( const char *name )
{
	if ( COM_CompareExtension( name, ".pak" ) ) {
		return ".pak";
	}

	if ( COM_CompareExtension( name, ".pk3" ) ) {
		return ".pk3";
	}

	return nullptr;
}

static void Com_DL_StripPackExtension( char *name )
{
	if ( !FS_StripExt( name, ".pk3" ) ) {
		FS_StripExt( name, ".pak" );
	}
}


/*
=================
Com_DL_Done
=================
*/
void Com_DL_Done( download_t *dl ) 
{
	if ( dl->func.lib )
		Sys_UnloadLibrary( dl->func.lib );
	dl->func = {};
}


/*
=================
Com_DL_Init
=================
*/
qboolean Com_DL_Init( download_t *dl )
{
#ifdef USE_CURL_DLOPEN
	Com_Printf( "Loading \"%s\"...", cl_cURLLib->string );
	if( ( dl->func.lib = Sys_LoadLibrary( cl_cURLLib->string ) ) == nullptr )
	{
#ifdef _WIN32
		return qfalse;
#else
		std::array<char, 1024> fn;

		Q_strncpyz( fn.data(), Sys_Pwd(), static_cast<int>( fn.size() ) );
		strncat( fn.data(), "/", fn.size() - strlen( fn.data() ) - 1 );
		strncat( fn.data(), cl_cURLLib->string, fn.size() - strlen( fn.data() ) - 1 );

		if ( ( dl->func.lib = Sys_LoadLibrary( fn.data() ) ) == nullptr )
		{
#ifdef ALTERNATE_CURL_LIB
			// On some linux distributions there is no libcurl.so.3, but only libcurl.so.4. That one works too.
			if( ( dl->func.lib = Sys_LoadLibrary( ALTERNATE_CURL_LIB ) ) == nullptr )
			{
				return qfalse;
			}
#else
			return qfalse;
#endif
		}
#endif /* _WIN32 */
	}

	Sys_LoadFunctionErrors(); // reset error count;

	dl->func.version = LoadDownloadCurlFunction<decltype(dl->func.version)>( dl, "curl_version" );
	dl->func.easy_escape = LoadDownloadCurlFunction<decltype(dl->func.easy_escape)>( dl, "curl_easy_escape" );
	dl->func.free = LoadDownloadCurlFunction<decltype(dl->func.free)>( dl, "curl_free" );

	dl->func.easy_init = LoadDownloadCurlFunction<decltype(dl->func.easy_init)>( dl, "curl_easy_init" );
	dl->func.easy_setopt = LoadDownloadCurlFunction<decltype(dl->func.easy_setopt)>( dl, "curl_easy_setopt" );
	dl->func.easy_perform = LoadDownloadCurlFunction<decltype(dl->func.easy_perform)>( dl, "curl_easy_perform" );
	dl->func.easy_cleanup = LoadDownloadCurlFunction<decltype(dl->func.easy_cleanup)>( dl, "curl_easy_cleanup" );
	dl->func.easy_getinfo = LoadDownloadCurlFunction<decltype(dl->func.easy_getinfo)>( dl, "curl_easy_getinfo" );
	dl->func.easy_strerror = LoadDownloadCurlFunction<decltype(dl->func.easy_strerror)>( dl, "curl_easy_strerror" );
	
	dl->func.multi_init = LoadDownloadCurlFunction<decltype(dl->func.multi_init)>( dl, "curl_multi_init" );
	dl->func.multi_add_handle = LoadDownloadCurlFunction<decltype(dl->func.multi_add_handle)>( dl, "curl_multi_add_handle" );
	dl->func.multi_remove_handle = LoadDownloadCurlFunction<decltype(dl->func.multi_remove_handle)>( dl, "curl_multi_remove_handle" );
	dl->func.multi_perform = LoadDownloadCurlFunction<decltype(dl->func.multi_perform)>( dl, "curl_multi_perform" );
	dl->func.multi_cleanup = LoadDownloadCurlFunction<decltype(dl->func.multi_cleanup)>( dl, "curl_multi_cleanup" );
	dl->func.multi_info_read = LoadDownloadCurlFunction<decltype(dl->func.multi_info_read)>( dl, "curl_multi_info_read" );
	dl->func.multi_strerror = LoadDownloadCurlFunction<decltype(dl->func.multi_strerror)>( dl, "curl_multi_strerror" );

	if ( Sys_LoadFunctionErrors() )
	{
		Com_DL_Done( dl );
		Com_Printf( "FAIL: One or more symbols not found\n" );
		return qfalse;
	}

	Com_Printf( "OK\n" );

	return qtrue;
#else

	dl->func.lib = nullptr;

	dl->func.version = curl_version;
	dl->func.easy_escape = curl_easy_escape;
	dl->func.free = reinterpret_cast<void (*)(char *)>( curl_free );

	dl->func.easy_init = curl_easy_init;
	dl->func.easy_setopt = curl_easy_setopt;
	dl->func.easy_perform = curl_easy_perform;
	dl->func.easy_cleanup = curl_easy_cleanup;
	dl->func.easy_getinfo = curl_easy_getinfo;
	dl->func.easy_strerror = curl_easy_strerror;
	
	dl->func.multi_init = curl_multi_init;
	dl->func.multi_add_handle = curl_multi_add_handle;
	dl->func.multi_remove_handle = curl_multi_remove_handle;
	dl->func.multi_perform = curl_multi_perform;
	dl->func.multi_cleanup = curl_multi_cleanup;
	dl->func.multi_info_read = curl_multi_info_read;
	dl->func.multi_strerror = curl_multi_strerror;

	return qtrue;
#endif /* USE_CURL_DLOPEN */
}


/*
=================
Com_DL_Cleanup
=================
*/
qboolean Com_DL_InProgress( const download_t *dl )
{
	if ( dl->cURL && dl->URL[0] )
		return qtrue;
	else
		return qfalse;
}


/*
=================
Com_DL_Cleanup
=================
*/
void Com_DL_Cleanup( download_t *dl )
{
	if( dl->cURLM )
	{
		if ( dl->cURL )
		{
			dl->func.multi_remove_handle( dl->cURLM, dl->cURL );
			dl->func.easy_cleanup( dl->cURL );
		}
		dl->func.multi_cleanup( dl->cURLM );
		dl->cURLM = nullptr;
		dl->cURL = nullptr;
	}
	else if( dl->cURL )
	{
		dl->func.easy_cleanup( dl->cURL );
		dl->cURL = nullptr;
	}
	if ( dl->fHandle != FS_INVALID_HANDLE )
	{
		CloseFile( dl->fHandle );
	}

	if ( dl->mapAutoDownload )
	{
		Cvar_Set( "cl_downloadName", "" );
		Cvar_Set( "cl_downloadSize", "0" );
		Cvar_Set( "cl_downloadCount", "0" );
		Cvar_Set( "cl_downloadTime", "0" );
	}

	dl->Size = 0;
	dl->Count = 0;

	dl->URL[0] = '\0';
	dl->Name[0] = '\0';
	dl->Ext[0] = '\0';
	if ( dl->TempName[0] )
	{
		FS_SV_HomeRemove( dl->TempName );
	}
	dl->TempName[0] = '\0';
	dl->progress[0] = '\0';
	dl->headerCheck = qfalse;
	dl->mapAutoDownload = qfalse;

	Com_DL_Done( dl );
}


static const char *sizeToString( int size )
{
	static std::array<char, 32> buf;
	if ( size < 1024 ) {
		Com_sprintf( buf.data(), static_cast<int>( buf.size() ), "%iB", size );
	} else if ( size < 1024*1024 ) {
		Com_sprintf( buf.data(), static_cast<int>( buf.size() ), "%iKB", size / 1024 );
	} else {
		Com_sprintf( buf.data(), static_cast<int>( buf.size() ), "%i.%iMB", size / (1024*1024), (size / (1024*1024/10 )) % 10 );
	}
	return buf.data();
}


/*
=================
Com_DL_CallbackProgress
=================
*/
#if CURL_AT_LEAST_VERSION(7, 32, 0)
static int Com_DL_CallbackProgress( void *data, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow )
#else
static int Com_DL_CallbackProgress( void *data, double dltotal, double dlnow, double ultotal, double ulnow )
#endif
{
#if CURL_AT_LEAST_VERSION(7, 55, 0)
	curl_off_t speed;
#else
	double speed;
#endif

#if CURL_AT_LEAST_VERSION(7, 32, 0)
	curl_off_t percentage;
#else
	double percentage;
#endif

	download_t *dl = static_cast<download_t *>( data );

	dl->Size = static_cast<int>( dltotal );
	dl->Count = static_cast<int>( dlnow );

	if ( dl->mapAutoDownload && cls.state == CA_CONNECTED )
	{
		if ( Key_IsDown( K_ESCAPE ) )
		{
			Com_Printf( "%s: aborted\n", dl->Name );
			return -1;
		}
		Cvar_SetIntegerValue( "cl_downloadSize", dl->Size );
		Cvar_SetIntegerValue( "cl_downloadCount", dl->Count );
	}

	if ( dl->Size ) {
#if CURL_AT_LEAST_VERSION(7, 32, 0)
		percentage = ( dlnow * 100 ) / dltotal;
#else
		percentage = ( dlnow / dltotal ) * 100.0;
#endif
		Com_sprintf( dl->progress, static_cast<int>( sizeof( dl->progress ) ), " downloading %s: %s (%i%%)",
			dl->Name, sizeToString( dl->Count ), static_cast<int>( percentage ) );
	} else {
		Com_sprintf( dl->progress, static_cast<int>( sizeof( dl->progress ) ), " downloading %s: %s",
			dl->Name, sizeToString( dl->Count ) );
	}

#if CURL_AT_LEAST_VERSION(7, 55, 0)
	if ( dl->func.easy_getinfo( dl->cURL, CURLINFO_SPEED_DOWNLOAD_T, &speed ) == CURLE_OK )
#else
	if ( dl->func.easy_getinfo( dl->cURL, CURLINFO_SPEED_DOWNLOAD, &speed ) == CURLE_OK )
#endif
	{
		Q_strcat( dl->progress, sizeof( dl->progress ), va( " %s/s", sizeToString( static_cast<int>( speed ) ) ) );
	}

	return 0;
}


/*
=================
Com_DL_CallbackWrite
=================
*/
static size_t Com_DL_CallbackWrite( void *ptr, size_t size, size_t nmemb, void *userdata )
{
	download_t *dl;
	const size_t bytes = size * nmemb;

	dl = static_cast<download_t *>( userdata );

	if ( dl->fHandle == FS_INVALID_HANDLE )
	{
		if ( !CL_ValidPakSignature( static_cast<const byte *>( ptr ), static_cast<int>( bytes ) ) ) 
		{
			Com_Printf( S_COLOR_YELLOW "Com_DL_CallbackWrite(): invalid pak signature for %s.\n",
				dl->Name );
			return static_cast<size_t>( -1 );
		}

		dl->fHandle = FS_SV_FOpenFileWrite( dl->TempName );
		if ( dl->fHandle == FS_INVALID_HANDLE ) 
		{
			return static_cast<size_t>( -1 );
		}
	}

	FileWrite( dl->fHandle, ptr, bytes );

	return bytes;
}


/*
=================
Com_DL_ValidFileName
=================
*/
qboolean Com_DL_ValidFileName( const char *fileName )
{
	int c;
	while ( (c = *fileName++) != '\0' )
	{
		if ( c == '/' || c == '\\' || c == ':' )
			return qfalse;
		if ( c < ' ' || c > '~' )
			return qfalse;
	}
	return qtrue;
}


/*
=================
Com_DL_HeaderCallback
=================
*/
static size_t Com_DL_HeaderCallback( void *ptr, size_t size, size_t nmemb, void *userdata )
{
	std::array<char, MAX_OSPATH> name;
	std::array<char, 1024> header;
	char *s, quote, *d;
	download_t *dl;
	int len;
	const size_t bytes = size * nmemb;

	if ( bytes >= header.size() )
	{
		Com_Printf( S_COLOR_RED "Com_DL_HeaderCallback: header is too large." );
		return static_cast<size_t>( -1 );
	}

	dl = static_cast<download_t *>( userdata );
	
	std::copy_n( static_cast<const char *>( ptr ), bytes, header.data() );
	header[ bytes ] = '\0';

	//Com_Printf( "h: %s\n--------------------------\n", header );

	s = const_cast<char *>( stristr( header.data(), "content-disposition:" ) );
	if ( s ) 
	{
		s += 20; // strlen( "content-disposition:" )
		s = const_cast<char *>( stristr( s, "filename=" ) );
		if ( s ) 
		{
			s += 9; // strlen( "filename=" )
			
			d = name.data();
			replace1( '\r', '\0', s );
			replace1( '\n', '\0', s );

			// prevent overflow
			if ( strlen( s ) >= name.size() )
				s[ name.size() - 1 ] = '\0';

			if ( *s == '\'' || *s == '"' )
				quote = *s++;
			else
				quote = '\0';

			// copy filename
			while ( *s != '\0' && *s != quote ) 
				*d++ = *s++;
			len = static_cast<int>( d - name.data() );
			*d++ = '\0';

			// validate
			if ( len < 5 || Com_DL_GetPackExtension( name.data() ) == nullptr || !Com_DL_ValidFileName( name.data() ) )
			{
				Com_Printf( S_COLOR_RED "Com_DL_HeaderCallback: bad file name '%s'\n", name.data() );
				return static_cast<size_t>( -1 );
			}

			// strip extension
			Q_strncpyz( dl->Ext, Com_DL_GetPackExtension( name.data() ), sizeof( dl->Ext ) );
			Com_DL_StripPackExtension( name.data() );

			// store in
			Q_strncpyz( dl->Name, name.data(), sizeof( dl->Name ) );
		}
	}

	return bytes;
}


/*
===============================================================
Com_DL_Begin()

Start downloading file from remoteURL and save it under fs_game/localName
==============================================================
*/
qboolean Com_DL_Begin( download_t *dl, const char *localName, const char *remoteURL, qboolean autoDownload )
{
	const char *s;

	if ( Com_DL_InProgress( dl ) )
	{
		Com_Printf( S_COLOR_YELLOW " already downloading %s\n", dl->Name );
		return qfalse;
	}

	Com_DL_Cleanup( dl );

	if ( !Com_DL_Init( dl ) ) 
	{
		Com_Printf( S_COLOR_YELLOW "Error initializing cURL library\n" );
		return qfalse;
	}

	dl->cURL = dl->func.easy_init();
	if ( !dl->cURL ) 
	{
		Com_Printf( S_COLOR_RED "Com_DL_Begin: easy_init() failed\n" );
		Com_DL_Cleanup( dl );
		return qfalse;
	}

	{
		ScopedCurlEscapedString escapedName( dl->func.easy_escape( dl->cURL, localName, 0 ),
			CurlEscapedStringDeleter{ dl } );
		if ( !escapedName ) 
		{
			Com_Printf( S_COLOR_RED "Com_DL_Begin: easy_escape() failed\n" );
			Com_DL_Cleanup( dl );
			return qfalse;
		}

		Q_strncpyz( dl->URL, remoteURL, sizeof( dl->URL ) );

		const std::vector<std::string> parsedMirrors = fnql::dl::ParseMirrorList( remoteURL );
		if ( !parsedMirrors.empty() ) {
			const fnql::dl::MirrorSource firstSrc = fnql::dl::ClassifyMirrorSource( parsedMirrors.front() );
			if ( firstSrc.kind == fnql::dl::SourceKind::GoogleDriveFile ||
				firstSrc.kind == fnql::dl::SourceKind::GitHubRepo ||
				firstSrc.kind == fnql::dl::SourceKind::GitHubReleases ||
				firstSrc.kind == fnql::dl::SourceKind::GoogleDriveFolder ||
				parsedMirrors.size() > 1 ) {
				const std::vector<std::string> candidates = fnql::dl::BuildCandidateUrlsForFile(
					localName, parsedMirrors, gDriveFolderCache,
					gManifestValid ? &gCachedManifest : nullptr, nullptr );
				if ( !candidates.empty() ) {
					Q_strncpyz( dl->URL, candidates.front().c_str(), sizeof( dl->URL ) );
					dl->headerCheck = qfalse;
				}
			}
		}

		if ( dl->URL[0] == '\0' || strcmp( dl->URL, remoteURL ) == 0 ) {
			if ( !Q_replace( "%1", escapedName.get(), dl->URL, sizeof( dl->URL ) ) )
			{
				const size_t urlLen = strlen( dl->URL );
				if ( urlLen > 0 && dl->URL[urlLen - 1] != '/' )
					Q_strcat( dl->URL, sizeof( dl->URL ), "/" );
				Q_strcat( dl->URL, sizeof( dl->URL ), escapedName.get() );
				dl->headerCheck = qfalse;
			}
			else
			{
				dl->headerCheck = qtrue;
			}
		}
	}

	Com_Printf( "URL: %s\n", dl->URL );

	if ( cl_dlDirectory->integer ) {
		Q_strncpyz( dl->gameDir, FS_GetBaseGameDir(), sizeof( dl->gameDir ) );
	} else {
		Q_strncpyz( dl->gameDir, FS_GetCurrentGameDir(), sizeof( dl->gameDir ) );
	}

	// try to extract game path from localName
	// dl->Name should contain only pak name without game dir and extension
	s = strrchr( localName, '/' );
	if ( s ) 
		Q_strncpyz( dl->Name, s+1, sizeof( dl->Name ) );
	else
		Q_strncpyz( dl->Name, localName, sizeof( dl->Name ) );

	Q_strncpyz( dl->Ext, ".pk3", sizeof( dl->Ext ) );
	if ( Com_DL_GetPackExtension( dl->Name ) != nullptr ) {
		Q_strncpyz( dl->Ext, Com_DL_GetPackExtension( dl->Name ), sizeof( dl->Ext ) );
		Com_DL_StripPackExtension( dl->Name );
	}
	if ( !dl->Name[0] )
	{
		Com_Printf( S_COLOR_YELLOW " empty filename after extension strip.\n" );
		return qfalse;
	}

	Com_sprintf( dl->TempName, sizeof( dl->TempName ), 
		"%s%c%s.%08x.tmp", dl->gameDir, PATH_SEP, dl->Name, rand() | (rand() << 16) );

	if ( com_developer->integer )
		dl->func.easy_setopt( dl->cURL, CURLOPT_VERBOSE, 1 );

	dl->func.easy_setopt( dl->cURL, CURLOPT_URL, dl->URL );
	dl->func.easy_setopt( dl->cURL, CURLOPT_TRANSFERTEXT, 0 );
	//dl->func.easy_setopt( dl->cURL, CURLOPT_REFERER, "q3a://127.0.0.1" );
	dl->func.easy_setopt( dl->cURL, CURLOPT_REFERER, dl->URL );
	dl->func.easy_setopt( dl->cURL, CURLOPT_USERAGENT, Q3_VERSION );
	dl->func.easy_setopt( dl->cURL, CURLOPT_WRITEFUNCTION, Com_DL_CallbackWrite );
	dl->func.easy_setopt( dl->cURL, CURLOPT_WRITEDATA, dl );
	if ( dl->headerCheck ) 
	{
		dl->func.easy_setopt( dl->cURL, CURLOPT_HEADERFUNCTION, Com_DL_HeaderCallback );
		dl->func.easy_setopt( dl->cURL, CURLOPT_HEADERDATA, dl );
	}
	dl->func.easy_setopt( dl->cURL, CURLOPT_NOPROGRESS, 0 );
#if CURL_AT_LEAST_VERSION(7, 32, 0)
	dl->func.easy_setopt( dl->cURL, CURLOPT_XFERINFOFUNCTION, Com_DL_CallbackProgress );
	dl->func.easy_setopt( dl->cURL, CURLOPT_XFERINFODATA, dl );
#else
	dl->func.easy_setopt( dl->cURL, CURLOPT_PROGRESSFUNCTION, Com_DL_CallbackProgress );
	dl->func.easy_setopt( dl->cURL, CURLOPT_PROGRESSDATA, dl );
#endif
	dl->func.easy_setopt( dl->cURL, CURLOPT_FAILONERROR, 1 );
	dl->func.easy_setopt( dl->cURL, CURLOPT_FOLLOWLOCATION, 1 );
	dl->func.easy_setopt( dl->cURL, CURLOPT_MAXREDIRS, 5 );
#if CURL_AT_LEAST_VERSION(7, 85, 0)
	dl->func.easy_setopt( dl->cURL, CURLOPT_PROTOCOLS_STR, ALLOWED_PROTOCOLS_STR );
#else
	dl->func.easy_setopt( dl->cURL, CURLOPT_PROTOCOLS, ALLOWED_PROTOCOLS );
#endif

#ifdef CURL_MAX_READ_SIZE
	dl->func.easy_setopt( dl->cURL, CURLOPT_BUFFERSIZE, CURL_MAX_READ_SIZE );
#endif

	dl->cURLM = dl->func.multi_init();

	if ( !dl->cURLM )
	{
		Com_DL_Cleanup( dl );
		Com_Printf( S_COLOR_RED "Com_DL_Begin: multi_init() failed\n" );
		return qfalse;
	}

	if ( dl->func.multi_add_handle( dl->cURLM, dl->cURL ) != CURLM_OK ) 
	{
		Com_DL_Cleanup( dl );
		Com_Printf( S_COLOR_RED "Com_DL_Begin: multi_add_handle() failed\n" );
		return qfalse;
	}

	dl->mapAutoDownload = autoDownload;

	if ( dl->mapAutoDownload )
	{
		Cvar_Set( "cl_downloadName", va( "%s%s", dl->Name, dl->Ext ) );
		Cvar_Set( "cl_downloadSize", "0" );
		Cvar_Set( "cl_downloadCount", "0" );
		Cvar_SetIntegerValue( "cl_downloadTime", cls.realtime );
	}

	return qtrue;
}


qboolean Com_DL_Perform( download_t *dl )
{
	std::array<char, sizeof( dl->TempName )> name;
	CURLMcode res;
	CURLMsg *msg;
	long code;
	int c, n;
	int i;

	res = dl->func.multi_perform( dl->cURLM, &c );

	n = 128;

	i = 0;
	while( res == CURLM_CALL_MULTI_PERFORM && i < n )
	{
		res = dl->func.multi_perform( dl->cURLM, &c );
		i++;
	}
	if( res == CURLM_CALL_MULTI_PERFORM )
	{
		return qtrue;
	}

	msg = dl->func.multi_info_read( dl->cURLM, &c );
	if( msg == nullptr )
	{
		return qtrue;
	}

	if ( dl->fHandle != FS_INVALID_HANDLE )
	{
		CloseFile( dl->fHandle );
	}

	if ( msg->msg == CURLMSG_DONE && msg->data.result == CURLE_OK )
	{
		bool autoDownload = dl->mapAutoDownload != qfalse;

		Com_sprintf( name.data(), static_cast<int>( name.size() ), "%s%c%s%s", dl->gameDir, PATH_SEP, dl->Name, dl->Ext );

		if ( !FS_SV_FileExists( name.data() ) )
		{
			FS_SV_Rename( dl->TempName, name.data() );
		}
		else
		{
			n = FS_GetZipChecksum( name.data() );
			Com_sprintf( name.data(), static_cast<int>( name.size() ), "%s%c%s.%08x%s", dl->gameDir, PATH_SEP, dl->Name, n, dl->Ext );

			if ( FS_SV_FileExists( name.data() ) )
				FS_SV_HomeRemove( name.data() );

			FS_SV_Rename( dl->TempName, name.data() );
		}

		Com_DL_Cleanup( dl );
		FS_Reload(); //clc.downloadRestart = qtrue;
		Com_Printf( S_COLOR_GREEN "%s downloaded\n", name.data() );
		if ( autoDownload )
		{
			if ( cls.state == CA_CONNECTED && !clc.demoplaying )
			{
				CL_AddReliableCommand( "donedl", qfalse ); // get new gamestate info from server
			} 
			else if ( clc.demoplaying )
			{
				// FIXME: there might be better solution than vid_restart
				cls.startCgame = qtrue;
				Cbuf_ExecuteText( EXEC_APPEND, "vid_restart\n" );
			}
		}
		return qfalse;
	}
	else
	{
		bool autoDownload = dl->mapAutoDownload != qfalse;
		dl->func.easy_getinfo( msg->easy_handle, CURLINFO_RESPONSE_CODE, &code );
		Com_Printf( S_COLOR_RED "Download Error: %s Code: %ld\n",
			dl->func.easy_strerror( msg->data.result ), code );
		Q_strncpyz( name.data(), dl->TempName, static_cast<int>( name.size() ) );
		Com_DL_Cleanup( dl );
		FS_SV_HomeRemove( name.data() );
		if ( autoDownload )
		{
			if ( cls.state == CA_CONNECTED )
			{
				Com_Error( ERR_DROP, "%s\n", "download error" );
			}
		}
	}

	return qtrue;
}

namespace {

size_t BgSyncWriteCallback( void *buffer, size_t size, size_t nmemb, void *userdata ) {
	const size_t bytes = size * nmemb;
	if ( gBgSync.phase != BgSyncState::Phase::DownloadFiles ) {
		return AppendToMemoryBufferCallback( buffer, size, nmemb, &gBgSync.memoryBuffer );
	}
	if ( gBgSync.fHandle == FS_INVALID_HANDLE ) {
		if ( gBgSync.streamingToDisk ) {
			return 0;
		}
		gBgSync.memoryBuffer.append( static_cast<const char *>( buffer ), bytes );
		if ( gBgSync.memoryBuffer.size() < 22 ) {
			return bytes;
		}
		if ( !CL_ValidPakSignature( reinterpret_cast<const byte *>( gBgSync.memoryBuffer.data() ),
			static_cast<int>( gBgSync.memoryBuffer.size() ) ) ) {
			gBgSync.streamingToDisk = true;
			if ( gBgSync.memoryBuffer.size() > kMaxProbeHtmlBytes ) {
				return 0;
			}
			return bytes;
		}
		gBgSync.fHandle = FS_SV_FOpenFileWrite( gBgSync.tempRelPath.c_str() );
		if ( gBgSync.fHandle == FS_INVALID_HANDLE ) {
			return static_cast<size_t>( -1 );
		}
		FileWrite( gBgSync.fHandle, gBgSync.memoryBuffer.data(), gBgSync.memoryBuffer.size() );
		gBgSync.memoryBuffer.clear();
		return bytes;
	}
	(void)userdata;
	FileWrite( gBgSync.fHandle, buffer, bytes );
	return bytes;
}

bool BgSyncAttachEasy( const char *url ) {
	gBgSync.CleanupTransfer();
	if ( !gBgSync.multi ) {
		gBgSync.multi = qcurl_multi_init();
		if ( !gBgSync.multi ) {
			return false;
		}
	}
	gBgSync.easy = qcurl_easy_init();
	if ( !gBgSync.easy ) {
		return false;
	}
	gBgSync.currentUrl = url ? url : "";
	ConfigureCommonCurlEasyOptions( gBgSync.easy, gBgSync.currentUrl.c_str(), gBgSync.currentUrl.c_str() );
	qcurl_easy_setopt_warn( gBgSync.easy, CURLOPT_WRITEFUNCTION, BgSyncWriteCallback );
	qcurl_easy_setopt_warn( gBgSync.easy, CURLOPT_WRITEDATA, nullptr );
	qcurl_easy_setopt_warn( gBgSync.easy, CURLOPT_NOPROGRESS, 1 );
	if ( qcurl_multi_add_handle( gBgSync.multi, gBgSync.easy ) != CURLM_OK ) {
		qcurl_easy_cleanup( gBgSync.easy );
		gBgSync.easy = nullptr;
		return false;
	}
	return true;
}

void BgSyncPrintAndReportFindings( const std::vector<fnql::dl::PakSyncFinding> &findings ) {
	int clientOutdatedCount = 0;
	int clientMissingCount = 0;
	int serverOutdatedCount = 0;
	int mismatchCount = 0;

	for ( const fnql::dl::PakSyncFinding &f : findings ) {
		if ( f.verdict == fnql::dl::PakSyncVerdict::UpToDate && !gBgSync.verbose ) {
			continue;
		}
		if ( f.verdict == fnql::dl::PakSyncVerdict::ClientAhead && !gBgSync.verbose ) {
			continue;
		}

		const char *color = S_COLOR_GREEN;
		switch ( f.verdict ) {
			case fnql::dl::PakSyncVerdict::UpToDate: color = S_COLOR_GREEN; break;
			case fnql::dl::PakSyncVerdict::ClientAhead: color = S_COLOR_CYAN; break;
			case fnql::dl::PakSyncVerdict::ClientMissing:
			case fnql::dl::PakSyncVerdict::ClientOutdated:
			case fnql::dl::PakSyncVerdict::ChecksumMismatch:
				color = S_COLOR_YELLOW;
				break;
			case fnql::dl::PakSyncVerdict::ServerOutdated:
			case fnql::dl::PakSyncVerdict::MirrorMissing:
				color = S_COLOR_RED;
				break;
		}

		Com_Printf( "%s[PakSync] %-15s %-38s client=%s (%s) server=%s (%s) mirror=%s (%s)\n",
			color,
			fnql::dl::PakSyncVerdictLabel( f.verdict ),
			f.name.c_str(),
			f.hasClient ? fnql::dl::FormatChecksumHex( f.clientChecksum ).c_str() : "none",
			f.hasClient ? fnql::dl::FormatDosDate( f.clientDosDate ).c_str() : "-",
			f.hasServer ? fnql::dl::FormatChecksumHex( f.serverChecksum ).c_str() : "none",
			f.hasServer ? fnql::dl::FormatDosDate( f.serverDosDate ).c_str() : "-",
			f.hasManifest ? fnql::dl::FormatChecksumHex( f.manifestChecksum ).c_str() : "none",
			f.hasManifest ? fnql::dl::FormatDosDate( f.manifestDosDate ).c_str() : "-" );

		if ( f.verdict == fnql::dl::PakSyncVerdict::ClientOutdated ) {
			++clientOutdatedCount;
		} else if ( f.verdict == fnql::dl::PakSyncVerdict::ClientMissing ) {
			++clientMissingCount;
		} else if ( f.verdict == fnql::dl::PakSyncVerdict::ServerOutdated ) {
			++serverOutdatedCount;
			if ( cls.state >= CA_CONNECTED && cls.state <= CA_ACTIVE &&
				!clc.demoplaying && clc.netchan.remoteAddress.type != NA_LOOPBACK ) {
				const std::int32_t refCrc = f.hasManifest ? f.manifestChecksum : f.clientChecksum;
				CL_AddReliableCommand( va( "pakstatus server_outdated %s 0x%08x 0x%08x",
					f.name.c_str(),
					static_cast<unsigned int>( f.serverChecksum ),
					static_cast<unsigned int>( refCrc ) ), qfalse );
			}
		} else if ( f.verdict == fnql::dl::PakSyncVerdict::ChecksumMismatch ) {
			++mismatchCount;
		}
	}

	if ( serverOutdatedCount > 0 ) {
		Com_Printf( S_COLOR_RED
			"[PakSync] WARNING: %d server pak(s) are OUTDATED compared to mirror/client files!\n",
			serverOutdatedCount );
	}
	if ( clientOutdatedCount > 0 || clientMissingCount > 0 ) {
		Com_Printf( S_COLOR_YELLOW
			"[PakSync] Client has %d outdated and %d missing pak(s). Run \\cl_syncpaks to update from mirrors.\n",
			clientOutdatedCount, clientMissingCount );
	} else if ( mismatchCount == 0 && serverOutdatedCount == 0 && gBgSync.verbose ) {
		Com_Printf( S_COLOR_GREEN "[PakSync] All checked pak files are up to date.\n" );
	}
}

bool BgSyncAdvance( void ) {
	while ( true ) {
		if ( gBgSync.phase == BgSyncState::Phase::ResolveFolders ) {
			if ( !gBgSync.currentFolderListingUrls.empty() &&
				gBgSync.currentFolderListingIdx < gBgSync.currentFolderListingUrls.size() ) {
				const std::string &url = gBgSync.currentFolderListingUrls[gBgSync.currentFolderListingIdx++];
				if ( BgSyncAttachEasy( url.c_str() ) ) {
					return true;
				}
				continue;
			}
			if ( !gBgSync.pendingFolderIds.empty() ) {
				const std::string id = gBgSync.pendingFolderIds.front();
				gBgSync.pendingFolderIds.erase( gBgSync.pendingFolderIds.begin() );
				gBgSync.currentFolderListingUrls = fnql::dl::BuildGoogleDriveFolderListingUrls( id );
				gBgSync.currentFolderListingIdx = 0;
				continue;
			}
			gBgSync.manifestUrls = fnql::dl::BuildManifestCandidateUrls(
				gBgSync.explicitManifestUrl, gBgSync.mirrors, gDriveFolderCache );
			gBgSync.manifestIdx = 0;
			gBgSync.phase = BgSyncState::Phase::ResolveManifest;
			continue;
		}

		if ( gBgSync.phase == BgSyncState::Phase::ResolveManifest ) {
			if ( gBgSync.manifestIdx < gBgSync.manifestUrls.size() ) {
				const std::string &url = gBgSync.manifestUrls[gBgSync.manifestIdx++];
				if ( BgSyncAttachEasy( url.c_str() ) ) {
					return true;
				}
				continue;
			}

			// Evaluation stage
			const std::vector<fnql::dl::PakVersionSnapshot> clientPaks = CollectClientPakSnapshots();
			const std::vector<fnql::dl::PakVersionSnapshot> serverPaks =
				( cls.state >= CA_CONNECTED && cls.state <= CA_ACTIVE )
				? CollectServerPakSnapshots() : std::vector<fnql::dl::PakVersionSnapshot>{};
			const fnql::dl::PakManifest *manifestPtr = gManifestValid ? &gCachedManifest : nullptr;
			const std::vector<fnql::dl::PakSyncFinding> findings =
				fnql::dl::EvaluatePakSync( clientPaks, serverPaks, manifestPtr );

			BgSyncPrintAndReportFindings( findings );

			if ( gBgSync.downloadOutdated ) {
				gBgSync.queue.clear();
				for ( const fnql::dl::PakSyncFinding &f : findings ) {
					if ( f.verdict == fnql::dl::PakSyncVerdict::ClientMissing ||
						f.verdict == fnql::dl::PakSyncVerdict::ClientOutdated ) {
						BgSyncState::PendingFile pf;
						pf.remoteName = f.name;
						pf.expectedChecksum = f.hasManifest ? f.manifestChecksum
							: ( f.hasServer ? f.serverChecksum : 0 );
						if ( f.hasClient && pf.expectedChecksum != 0 ) {
							std::string base = f.name;
							const std::size_t dot = base.rfind( '.' );
							if ( dot != std::string::npos ) {
								pf.localName = base.substr( 0, dot ) + "." +
									va( "%08x", static_cast<unsigned int>( pf.expectedChecksum ) ) +
									base.substr( dot );
								pf.replaceOutdated = true;
							} else {
								pf.localName = f.name;
							}
						} else {
							pf.localName = f.name;
						}
						gBgSync.queue.push_back( std::move( pf ) );
					}
				}
				// Also include any manifest paks the client doesn't have at all when not connected
				if ( manifestPtr ) {
					for ( const fnql::dl::ManifestPakEntry &entry : manifestPtr->paks ) {
						const bool alreadyKnown = std::any_of( findings.begin(), findings.end(),
							[&]( const fnql::dl::PakSyncFinding &f ) {
								return Q_stricmp( f.name.c_str(), entry.name.c_str() ) == 0;
							} );
						if ( !alreadyKnown ) {
							BgSyncState::PendingFile pf;
							pf.remoteName = entry.name;
							pf.localName = entry.name;
							pf.expectedChecksum = entry.hasChecksum ? entry.checksum : 0;
							gBgSync.queue.push_back( std::move( pf ) );
						}
					}
				}

				if ( !gBgSync.queue.empty() ) {
					gBgSync.phase = BgSyncState::Phase::DownloadFiles;
					gBgSync.queueIdx = 0;
					gBgSync.fileUrls.clear();
					continue;
				}
			}

			return false;
		}

		if ( gBgSync.phase == BgSyncState::Phase::DownloadFiles ) {
			if ( gBgSync.queueIdx >= gBgSync.queue.size() ) {
				if ( gBgSync.anyUpdated ) {
					Com_Printf( S_COLOR_GREEN "[PakSync] Updated %d pak file(s). Restarting filesystem...\n",
						gBgSync.updatedCount );
					FS_Restart( clc.checksumFeed );
				}
				return false;
			}

			const BgSyncState::PendingFile &item = gBgSync.queue[gBgSync.queueIdx];
			if ( gBgSync.fileUrls.empty() ) {
				const std::int32_t *crcPtr = item.expectedChecksum != 0 ? &item.expectedChecksum : nullptr;
				gBgSync.fileUrls = fnql::dl::BuildCandidateUrlsForFile(
					item.remoteName,
					gBgSync.mirrors,
					gDriveFolderCache,
					gManifestValid ? &gCachedManifest : nullptr,
					crcPtr );
				gBgSync.fileUrlIdx = 0;
				gBgSync.confirmRedirects = 0;
			}

			if ( gBgSync.fileUrlIdx < gBgSync.fileUrls.size() ) {
				const std::string &url = gBgSync.fileUrls[gBgSync.fileUrlIdx++];
				gBgSync.tempRelPath = item.localName + ".sync.tmp";
				Com_Printf( "[PakSync] Downloading %s from %s\n", item.remoteName.c_str(), url.c_str() );
				if ( BgSyncAttachEasy( url.c_str() ) ) {
					return true;
				}
				continue;
			}

			Com_Printf( S_COLOR_RED "[PakSync] Failed to download '%s' from all mirrors.\n",
				item.remoteName.c_str() );
			++gBgSync.queueIdx;
			gBgSync.fileUrls.clear();
			continue;
		}

		return false;
	}
}

} // namespace

void CL_cURL_StartBackgroundSyncCheck( qboolean downloadOutdated, qboolean verbose )
{
	if ( !CL_cURL_Init() ) {
		if ( verbose ) {
			Com_Printf( S_COLOR_YELLOW "[PakSync] cURL library unavailable.\n" );
		}
		return;
	}

	gBgSync.Reset();
	gBgSync.active = true;
	gBgSync.downloadOutdated = downloadOutdated != qfalse;
	gBgSync.verbose = verbose != qfalse;

	const std::string combinedMirrors = CombineMirrorStrings( {
		clc.sv_dlMirrors,
		clc.sv_dlURL,
		cl_dlMirrors ? cl_dlMirrors->string : "",
		Cvar_VariableString( "cl_dlURL" )
	} );
	gBgSync.mirrors = fnql::dl::ParseMirrorList( combinedMirrors );
	if ( cl_dlManifest && cl_dlManifest->string[0] ) {
		gBgSync.explicitManifestUrl = cl_dlManifest->string;
	} else if ( clc.sv_dlManifest[0] ) {
		gBgSync.explicitManifestUrl = clc.sv_dlManifest;
	}

	const std::string currentGameDir = FS_GetCurrentGameDir();
	for ( const std::string &m : gBgSync.mirrors ) {
		const fnql::dl::MirrorSource src = fnql::dl::ClassifyMirrorSource( m );
		if ( src.kind == fnql::dl::SourceKind::GoogleDriveFolder ) {
			const auto it = gDriveFolderCache.find( src.driveId );
			if ( it == gDriveFolderCache.end() ) {
				EnqueueFolderIfUncached( gBgSync.pendingFolderIds, src.driveId );
			} else if ( !currentGameDir.empty() ) {
				QueueSubfolderIfMatched( it->second, currentGameDir + "/dummy.pk3", gBgSync.pendingFolderIds );
			}
		} else if ( src.kind == fnql::dl::SourceKind::ManifestJson && gBgSync.explicitManifestUrl.empty() ) {
			gBgSync.explicitManifestUrl = m;
		}
	}

	gBgSync.phase = BgSyncState::Phase::ResolveFolders;
	if ( !BgSyncAdvance() ) {
		gBgSync.Reset();
	}
}

void CL_cURL_PollBackgroundSyncCheck( void )
{
	if ( !gBgSync.active || !gBgSync.multi ) {
		return;
	}

	int running = 0;
	CURLMcode res = qcurl_multi_perform( gBgSync.multi, &running );
	int steps = 0;
	while ( res == CURLM_CALL_MULTI_PERFORM && steps < 64 ) {
		res = qcurl_multi_perform( gBgSync.multi, &running );
		++steps;
	}
	if ( res == CURLM_CALL_MULTI_PERFORM ) {
		return;
	}

	int msgs = 0;
	CURLMsg *msg = qcurl_multi_info_read( gBgSync.multi, &msgs );
	if ( !msg ) {
		return;
	}

	const CURLcode result = msg->data.result;
	if ( gBgSync.fHandle != FS_INVALID_HANDLE ) {
		CloseFile( gBgSync.fHandle );
	}

	if ( gBgSync.phase == BgSyncState::Phase::ResolveFolders ) {
		if ( result == CURLE_OK && !gBgSync.memoryBuffer.empty() ) {
			std::vector<fnql::dl::DriveEntry> entries =
				fnql::dl::ParseGoogleDriveFolderHtml( gBgSync.memoryBuffer );
			if ( !entries.empty() ) {
				const fnql::dl::MirrorSource src = fnql::dl::ClassifyMirrorSource( gBgSync.currentUrl );
				if ( !src.driveId.empty() ) {
					gDriveFolderCache[src.driveId] = entries;
					const std::string currentGameDir = FS_GetCurrentGameDir();
					if ( !currentGameDir.empty() ) {
						QueueSubfolderIfMatched( entries, currentGameDir + "/dummy.pk3", gBgSync.pendingFolderIds );
					}
				}
				gBgSync.currentFolderListingUrls.clear();
				gBgSync.currentFolderListingIdx = 0;
			}
		}
	} else if ( gBgSync.phase == BgSyncState::Phase::ResolveManifest ) {
		if ( result == CURLE_OK && !gBgSync.memoryBuffer.empty() ) {
			fnql::dl::PakManifest parsed;
			if ( fnql::dl::ParsePakManifestJson( gBgSync.memoryBuffer, parsed ) ) {
				gCachedManifest = std::move( parsed );
				gManifestValid = true;
				gManifestFetched = true;
				gBgSync.manifestIdx = gBgSync.manifestUrls.size();
			}
		}
	} else if ( gBgSync.phase == BgSyncState::Phase::DownloadFiles &&
		gBgSync.queueIdx < gBgSync.queue.size() ) {
		const BgSyncState::PendingFile &item = gBgSync.queue[gBgSync.queueIdx];
		if ( result == CURLE_OK && gBgSync.fHandle == FS_INVALID_HANDLE && !gBgSync.memoryBuffer.empty() ) {
			if ( !fnql::dl::IsGitLfsPointer( gBgSync.memoryBuffer ) && gBgSync.confirmRedirects < 2 ) {
				const std::string confirmed = fnql::dl::ExtractGoogleDriveConfirmUrl(
					gBgSync.memoryBuffer, gBgSync.currentUrl );
				if ( !confirmed.empty() ) {
					++gBgSync.confirmRedirects;
					gBgSync.fileUrls.insert(
						gBgSync.fileUrls.begin() + static_cast<std::ptrdiff_t>( gBgSync.fileUrlIdx ),
						confirmed );
				}
			}
		} else if ( result == CURLE_OK && gBgSync.fHandle != FS_INVALID_HANDLE ) {
			bool ok = true;
			if ( item.expectedChecksum != 0 ) {
				const char *tempOS = FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ),
					gBgSync.tempRelPath.c_str(), nullptr );
				const int actualSum = FS_GetZipChecksum( tempOS );
				if ( actualSum != item.expectedChecksum ) {
					ok = false;
					Com_Printf( S_COLOR_YELLOW "[PakSync] Mirror '%s' served wrong checksum (0x%08x != 0x%08x)\n",
						gBgSync.currentUrl.c_str(),
						static_cast<unsigned int>( actualSum ),
						static_cast<unsigned int>( item.expectedChecksum ) );
				}
			}
			if ( ok ) {
				const std::string completedTemp = gBgSync.tempRelPath;
				gBgSync.tempRelPath.clear();
				FS_SV_Rename( completedTemp.c_str(), item.localName.c_str() );
				if ( item.replaceOutdated ||
					( cl_dlReplaceOutdated && cl_dlReplaceOutdated->integer &&
					Q_stricmp( item.localName.c_str(), item.remoteName.c_str() ) != 0 ) ) {
					FS_QueuePakReplacement( item.localName.c_str(), item.remoteName.c_str() );
				}
				gBgSync.anyUpdated = true;
				++gBgSync.updatedCount;
				++gBgSync.queueIdx;
				gBgSync.fileUrls.clear();
			}
		}
	}

	if ( !BgSyncAdvance() ) {
		gBgSync.Reset();
	}
}

#endif /* USE_CURL */
