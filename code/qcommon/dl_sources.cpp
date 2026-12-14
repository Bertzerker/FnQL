/*
===========================================================================
Copyright (C) 2026 FnQL contributors

FnQL is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version.
===========================================================================
*/

#include "dl_sources.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

namespace fnql::dl {

namespace {

std::string ToLowerAscii( std::string_view input ) {
	std::string out( input );
	for ( char &ch : out ) {
		ch = static_cast<char>( std::tolower( static_cast<unsigned char>( ch ) ) );
	}
	return out;
}

bool StartsWithCaseInsensitive( std::string_view text, std::string_view prefix ) {
	if ( text.size() < prefix.size() ) {
		return false;
	}
	for ( std::size_t i = 0; i < prefix.size(); ++i ) {
		if ( std::tolower( static_cast<unsigned char>( text[i] ) ) !=
			std::tolower( static_cast<unsigned char>( prefix[i] ) ) ) {
			return false;
		}
	}
	return true;
}

bool EndsWithCaseInsensitive( std::string_view text, std::string_view suffix ) {
	if ( text.size() < suffix.size() ) {
		return false;
	}
	const std::size_t offset = text.size() - suffix.size();
	for ( std::size_t i = 0; i < suffix.size(); ++i ) {
		if ( std::tolower( static_cast<unsigned char>( text[offset + i] ) ) !=
			std::tolower( static_cast<unsigned char>( suffix[i] ) ) ) {
			return false;
		}
	}
	return true;
}

std::string_view TrimAscii( std::string_view text ) {
	while ( !text.empty() && std::isspace( static_cast<unsigned char>( text.front() ) ) ) {
		text.remove_prefix( 1 );
	}
	while ( !text.empty() && std::isspace( static_cast<unsigned char>( text.back() ) ) ) {
		text.remove_suffix( 1 );
	}
	return text;
}

std::string StripTrailingSlashes( std::string_view url ) {
	while ( !url.empty() && url.back() == '/' ) {
		url.remove_suffix( 1 );
	}
	return std::string( url );
}

bool IsValidDriveIdChar( char ch ) {
	const unsigned char u = static_cast<unsigned char>( ch );
	return std::isalnum( u ) || ch == '_' || ch == '-';
}

bool IsValidDriveId( std::string_view id ) {
	if ( id.size() < 8 || id.size() > 128 ) {
		return false;
	}
	for ( char ch : id ) {
		if ( !IsValidDriveIdChar( ch ) ) {
			return false;
		}
	}
	return true;
}

bool IsSafeRelativePakPath( std::string_view path ) {
	if ( path.empty() || path.front() == '/' || path.front() == '\\' ) {
		return false;
	}
	if ( path.find( ".." ) != std::string_view::npos ) {
		return false;
	}
	for ( char ch : path ) {
		const unsigned char u = static_cast<unsigned char>( ch );
		if ( u < 0x20 || u == 0x7f || ch == '\\' || ch == ':' ) {
			return false;
		}
	}
	return true;
}

std::string UrlEncodeComponent( std::string_view value ) {
	static constexpr char kHex[] = "0123456789ABCDEF";
	std::string out;
	out.reserve( value.size() );
	for ( unsigned char ch : value ) {
		if ( std::isalnum( ch ) || ch == '-' || ch == '_' || ch == '.' || ch == '~' ) {
			out.push_back( static_cast<char>( ch ) );
		} else {
			out.push_back( '%' );
			out.push_back( kHex[( ch >> 4 ) & 0x0f] );
			out.push_back( kHex[ch & 0x0f] );
		}
	}
	return out;
}

std::string UrlEncodePathSegments( std::string_view path ) {
	std::string out;
	std::size_t pos = 0;
	while ( pos < path.size() ) {
		const std::size_t slash = path.find( '/', pos );
		if ( slash == std::string_view::npos ) {
			out += UrlEncodeComponent( path.substr( pos ) );
			break;
		}
		out += UrlEncodeComponent( path.substr( pos, slash - pos ) );
		out.push_back( '/' );
		pos = slash + 1;
	}
	return out;
}

struct ParsedUrl {
	std::string scheme;
	std::string host;
	std::string path;
	std::string query;
};

ParsedUrl SplitUrl( std::string_view url ) {
	ParsedUrl parts;
	const std::size_t schemeEnd = url.find( "://" );
	if ( schemeEnd == std::string_view::npos ) {
		return parts;
	}
	parts.scheme = ToLowerAscii( url.substr( 0, schemeEnd ) );
	std::string_view rest = url.substr( schemeEnd + 3 );

	const std::size_t fragPos = rest.find( '#' );
	if ( fragPos != std::string_view::npos ) {
		rest = rest.substr( 0, fragPos );
	}
	const std::size_t queryPos = rest.find( '?' );
	if ( queryPos != std::string_view::npos ) {
		parts.query = std::string( rest.substr( queryPos + 1 ) );
		rest = rest.substr( 0, queryPos );
	}
	const std::size_t slashPos = rest.find( '/' );
	if ( slashPos == std::string_view::npos ) {
		parts.host = ToLowerAscii( rest );
	} else {
		parts.host = ToLowerAscii( rest.substr( 0, slashPos ) );
		parts.path = std::string( rest.substr( slashPos ) );
	}
	return parts;
}

std::string ExtractQueryParam( std::string_view query, std::string_view key ) {
	std::size_t pos = 0;
	while ( pos < query.size() ) {
		const std::size_t amp = query.find( '&', pos );
		const std::string_view pair = amp == std::string_view::npos
			? query.substr( pos )
			: query.substr( pos, amp - pos );
		const std::size_t eq = pair.find( '=' );
		if ( eq != std::string_view::npos && pair.substr( 0, eq ) == key ) {
			return std::string( pair.substr( eq + 1 ) );
		}
		if ( amp == std::string_view::npos ) {
			break;
		}
		pos = amp + 1;
	}
	return {};
}

std::vector<std::string_view> SplitPathSegments( std::string_view path ) {
	std::vector<std::string_view> segments;
	std::size_t pos = 0;
	while ( pos < path.size() ) {
		while ( pos < path.size() && path[pos] == '/' ) {
			++pos;
		}
		if ( pos >= path.size() ) {
			break;
		}
		const std::size_t next = path.find( '/', pos );
		if ( next == std::string_view::npos ) {
			segments.push_back( path.substr( pos ) );
			break;
		}
		segments.push_back( path.substr( pos, next - pos ) );
		pos = next + 1;
	}
	return segments;
}

std::string DecodeBasicHtmlEntities( std::string_view input ) {
	std::string out;
	out.reserve( input.size() );
	for ( std::size_t i = 0; i < input.size(); ++i ) {
		if ( input[i] == '&' ) {
			const std::string_view rest = input.substr( i );
			if ( rest.rfind( "&amp;", 0 ) == 0 ) {
				out.push_back( '&' );
				i += 4;
				continue;
			}
			if ( rest.rfind( "&quot;", 0 ) == 0 ) {
				out.push_back( '"' );
				i += 5;
				continue;
			}
			if ( rest.rfind( "&#39;", 0 ) == 0 || rest.rfind( "&apos;", 0 ) == 0 ) {
				out.push_back( '\'' );
				i += ( rest[1] == '#' ) ? 4 : 5;
				continue;
			}
			if ( rest.rfind( "&lt;", 0 ) == 0 ) {
				out.push_back( '<' );
				i += 3;
				continue;
			}
			if ( rest.rfind( "&gt;", 0 ) == 0 ) {
				out.push_back( '>' );
				i += 3;
				continue;
			}
		}
		out.push_back( input[i] );
	}
	return out;
}

std::string StripHtmlTags( std::string_view input ) {
	std::string out;
	out.reserve( input.size() );
	bool inTag = false;
	for ( char ch : input ) {
		if ( ch == '<' ) {
			inTag = true;
			continue;
		}
		if ( ch == '>' ) {
			inTag = false;
			continue;
		}
		if ( !inTag ) {
			out.push_back( ch );
		}
	}
	return std::string( TrimAscii( DecodeBasicHtmlEntities( out ) ) );
}

void AppendUniqueUrl( std::vector<std::string> &out, std::unordered_set<std::string> &seen, std::string url ) {
	if ( !IsAllowedRemoteUrl( url ) ) {
		return;
	}
	if ( seen.insert( url ).second ) {
		out.push_back( std::move( url ) );
	}
}

void AppendDirectMirrorCandidates(
	std::vector<std::string> &out,
	std::unordered_set<std::string> &seen,
	std::string_view baseUrl,
	std::string_view remoteName,
	std::string_view baseName ) {
	const std::size_t patternPos = baseUrl.find( "%1" );
	if ( patternPos != std::string_view::npos ) {
		const std::string escapedRemote = UrlEncodePathSegments( remoteName );
		std::string url( baseUrl );
		url.replace( patternPos, 2, escapedRemote );
		AppendUniqueUrl( out, seen, std::move( url ) );
		if ( baseName != remoteName ) {
			std::string flatUrl( baseUrl );
			flatUrl.replace( patternPos, 2, UrlEncodeComponent( baseName ) );
			AppendUniqueUrl( out, seen, std::move( flatUrl ) );
		}
		return;
	}

	const std::string trimmed = StripTrailingSlashes( baseUrl );
	AppendUniqueUrl( out, seen, trimmed + "/" + UrlEncodePathSegments( remoteName ) );
	if ( baseName != remoteName ) {
		AppendUniqueUrl( out, seen, trimmed + "/" + UrlEncodeComponent( baseName ) );
	}
}

void AppendGitHubBranchCandidates(
	std::vector<std::string> &out,
	std::unordered_set<std::string> &seen,
	const MirrorSource &src,
	std::string_view branch,
	std::string_view remoteName,
	std::string_view baseName ) {
	const std::string encodedSub = src.subPath.empty()
		? std::string()
		: UrlEncodePathSegments( src.subPath ) + "/";
	const std::string rawBase = "https://raw.githubusercontent.com/" +
		UrlEncodeComponent( src.owner ) + "/" + UrlEncodeComponent( src.repo ) + "/" +
		UrlEncodeComponent( branch ) + "/" + encodedSub;
	const std::string mediaBase = "https://media.githubusercontent.com/media/" +
		UrlEncodeComponent( src.owner ) + "/" + UrlEncodeComponent( src.repo ) + "/" +
		UrlEncodeComponent( branch ) + "/" + encodedSub;

	AppendUniqueUrl( out, seen, rawBase + UrlEncodePathSegments( remoteName ) );
	if ( baseName != remoteName ) {
		AppendUniqueUrl( out, seen, rawBase + UrlEncodeComponent( baseName ) );
	}
	// Git LFS fallback for large pak files stored via LFS in GitHub repos.
	AppendUniqueUrl( out, seen, mediaBase + UrlEncodePathSegments( remoteName ) );
	if ( baseName != remoteName ) {
		AppendUniqueUrl( out, seen, mediaBase + UrlEncodeComponent( baseName ) );
	}
}

// Lightweight recursive-descent JSON parser (zero external dependencies).
enum class JsonType : std::uint8_t {
	Null,
	Bool,
	Number,
	String,
	Array,
	Object
};

struct JsonValue {
	JsonType type = JsonType::Null;
	bool boolVal = false;
	double numVal = 0.0;
	std::int64_t intVal = 0;
	std::string strVal;
	std::vector<JsonValue> arrVal;
	std::vector<std::pair<std::string, JsonValue>> objVal;

	const JsonValue *Find( std::string_view key ) const {
		if ( type != JsonType::Object ) {
			return nullptr;
		}
		for ( const auto &kv : objVal ) {
			if ( kv.first == key ) {
				return &kv.second;
			}
		}
		return nullptr;
	}
};

class JsonParser {
public:
	explicit JsonParser( std::string_view src ) : src_( src ) {}

	bool Parse( JsonValue &out ) {
		if ( src_.size() > 4u * 1024u * 1024u ) {
			return false;
		}
		SkipWhitespace();
		if ( !ParseValue( out, 0 ) ) {
			return false;
		}
		SkipWhitespace();
		return pos_ == src_.size();
	}

private:
	static constexpr int kMaxDepth = 32;
	std::string_view src_;
	std::size_t pos_ = 0;

	void SkipWhitespace() {
		while ( pos_ < src_.size() ) {
			const char c = src_[pos_];
			if ( c == ' ' || c == '\t' || c == '\n' || c == '\r' ) {
				++pos_;
			} else {
				break;
			}
		}
	}

	bool Consume( char expected ) {
		if ( pos_ < src_.size() && src_[pos_] == expected ) {
			++pos_;
			return true;
		}
		return false;
	}

	bool ParseValue( JsonValue &out, int depth ) {
		if ( depth > kMaxDepth ) {
			return false;
		}
		SkipWhitespace();
		if ( pos_ >= src_.size() ) {
			return false;
		}
		const char c = src_[pos_];
		if ( c == '"' ) {
			out.type = JsonType::String;
			return ParseString( out.strVal );
		}
		if ( c == '{' ) {
			return ParseObject( out, depth );
		}
		if ( c == '[' ) {
			return ParseArray( out, depth );
		}
		if ( c == 't' && src_.substr( pos_, 4 ) == "true" ) {
			out.type = JsonType::Bool;
			out.boolVal = true;
			pos_ += 4;
			return true;
		}
		if ( c == 'f' && src_.substr( pos_, 5 ) == "false" ) {
			out.type = JsonType::Bool;
			out.boolVal = false;
			pos_ += 5;
			return true;
		}
		if ( c == 'n' && src_.substr( pos_, 4 ) == "null" ) {
			out.type = JsonType::Null;
			pos_ += 4;
			return true;
		}
		if ( c == '-' || std::isdigit( static_cast<unsigned char>( c ) ) ) {
			return ParseNumber( out );
		}
		return false;
	}

	bool ParseString( std::string &out ) {
		if ( !Consume( '"' ) ) {
			return false;
		}
		out.clear();
		while ( pos_ < src_.size() ) {
			const char c = src_[pos_++];
			if ( c == '"' ) {
				return true;
			}
			if ( static_cast<unsigned char>( c ) < 0x20 ) {
				return false;
			}
			if ( c != '\\' ) {
				out.push_back( c );
				continue;
			}
			if ( pos_ >= src_.size() ) {
				return false;
			}
			const char esc = src_[pos_++];
			switch ( esc ) {
				case '"': out.push_back( '"' ); break;
				case '\\': out.push_back( '\\' ); break;
				case '/': out.push_back( '/' ); break;
				case 'b': out.push_back( '\b' ); break;
				case 'f': out.push_back( '\f' ); break;
				case 'n': out.push_back( '\n' ); break;
				case 'r': out.push_back( '\r' ); break;
				case 't': out.push_back( '\t' ); break;
				case 'u': {
					if ( pos_ + 4 > src_.size() ) {
						return false;
					}
					unsigned int code = 0;
					for ( int i = 0; i < 4; ++i ) {
						const char h = src_[pos_++];
						code <<= 4;
						if ( h >= '0' && h <= '9' ) code |= static_cast<unsigned int>( h - '0' );
						else if ( h >= 'a' && h <= 'f' ) code |= static_cast<unsigned int>( h - 'a' + 10 );
						else if ( h >= 'A' && h <= 'F' ) code |= static_cast<unsigned int>( h - 'A' + 10 );
						else return false;
					}
					if ( code < 0x80 ) {
						out.push_back( static_cast<char>( code ) );
					} else if ( code < 0x800 ) {
						out.push_back( static_cast<char>( 0xC0 | ( code >> 6 ) ) );
						out.push_back( static_cast<char>( 0x80 | ( code & 0x3F ) ) );
					} else {
						out.push_back( static_cast<char>( 0xE0 | ( code >> 12 ) ) );
						out.push_back( static_cast<char>( 0x80 | ( ( code >> 6 ) & 0x3F ) ) );
						out.push_back( static_cast<char>( 0x80 | ( code & 0x3F ) ) );
					}
					break;
				}
				default:
					return false;
			}
		}
		return false;
	}

	bool ParseNumber( JsonValue &out ) {
		const std::size_t start = pos_;
		if ( src_[pos_] == '-' ) {
			++pos_;
		}
		if ( pos_ >= src_.size() || !std::isdigit( static_cast<unsigned char>( src_[pos_] ) ) ) {
			return false;
		}
		while ( pos_ < src_.size() && std::isdigit( static_cast<unsigned char>( src_[pos_] ) ) ) {
			++pos_;
		}
		bool isFloat = false;
		if ( pos_ < src_.size() && src_[pos_] == '.' ) {
			isFloat = true;
			++pos_;
			if ( pos_ >= src_.size() || !std::isdigit( static_cast<unsigned char>( src_[pos_] ) ) ) {
				return false;
			}
			while ( pos_ < src_.size() && std::isdigit( static_cast<unsigned char>( src_[pos_] ) ) ) {
				++pos_;
			}
		}
		if ( pos_ < src_.size() && ( src_[pos_] == 'e' || src_[pos_] == 'E' ) ) {
			isFloat = true;
			++pos_;
			if ( pos_ < src_.size() && ( src_[pos_] == '+' || src_[pos_] == '-' ) ) {
				++pos_;
			}
			if ( pos_ >= src_.size() || !std::isdigit( static_cast<unsigned char>( src_[pos_] ) ) ) {
				return false;
			}
			while ( pos_ < src_.size() && std::isdigit( static_cast<unsigned char>( src_[pos_] ) ) ) {
				++pos_;
			}
		}
		const std::string token( src_.substr( start, pos_ - start ) );
		out.type = JsonType::Number;
		out.numVal = std::strtod( token.c_str(), nullptr );
		out.intVal = isFloat ? static_cast<std::int64_t>( out.numVal )
			: std::strtoll( token.c_str(), nullptr, 10 );
		return true;
	}

	bool ParseArray( JsonValue &out, int depth ) {
		if ( !Consume( '[' ) ) {
			return false;
		}
		out.type = JsonType::Array;
		SkipWhitespace();
		if ( Consume( ']' ) ) {
			return true;
		}
		while ( true ) {
			JsonValue item;
			if ( !ParseValue( item, depth + 1 ) ) {
				return false;
			}
			out.arrVal.push_back( std::move( item ) );
			SkipWhitespace();
			if ( Consume( ']' ) ) {
				return true;
			}
			if ( !Consume( ',' ) ) {
				return false;
			}
		}
	}

	bool ParseObject( JsonValue &out, int depth ) {
		if ( !Consume( '{' ) ) {
			return false;
		}
		out.type = JsonType::Object;
		SkipWhitespace();
		if ( Consume( '}' ) ) {
			return true;
		}
		while ( true ) {
			SkipWhitespace();
			std::string key;
			if ( !ParseString( key ) ) {
				return false;
			}
			SkipWhitespace();
			if ( !Consume( ':' ) ) {
				return false;
			}
			JsonValue val;
			if ( !ParseValue( val, depth + 1 ) ) {
				return false;
			}
			out.objVal.emplace_back( std::move( key ), std::move( val ) );
			SkipWhitespace();
			if ( Consume( '}' ) ) {
				return true;
			}
			if ( !Consume( ',' ) ) {
				return false;
			}
		}
	}
};

std::string NormalizePakKey( std::string_view name ) {
	std::string normalized = NormalizePakName( name );
	return ToLowerAscii( normalized );
}

std::string ExtractAttrValue( std::string_view tag, std::string_view attrName ) {
	const std::string lowerTag = ToLowerAscii( tag );
	const std::string needle = ToLowerAscii( attrName ) + "=";
	std::size_t pos = 0;
	while ( pos < lowerTag.size() ) {
		const std::size_t found = lowerTag.find( needle, pos );
		if ( found == std::string::npos ) {
			return {};
		}
		if ( found > 0 && !std::isspace( static_cast<unsigned char>( lowerTag[found - 1] ) ) ) {
			pos = found + needle.size();
			continue;
		}
		std::size_t valStart = found + needle.size();
		if ( valStart >= tag.size() ) {
			return {};
		}
		const char quote = tag[valStart];
		if ( quote == '"' || quote == '\'' ) {
			++valStart;
			const std::size_t valEnd = tag.find( quote, valStart );
			if ( valEnd == std::string_view::npos ) {
				return {};
			}
			return DecodeBasicHtmlEntities( tag.substr( valStart, valEnd - valStart ) );
		}
		std::size_t valEnd = valStart;
		while ( valEnd < tag.size() && !std::isspace( static_cast<unsigned char>( tag[valEnd] ) ) && tag[valEnd] != '>' ) {
			++valEnd;
		}
		return DecodeBasicHtmlEntities( tag.substr( valStart, valEnd - valStart ) );
	}
	return {};
}

const DriveEntry *LookupDriveEntry(
	const std::vector<DriveEntry> &entries,
	std::string_view filename,
	bool wantFolder ) {
	for ( const DriveEntry &entry : entries ) {
		if ( entry.isFolder != wantFolder ) {
			continue;
		}
		if ( ToLowerAscii( entry.name ) == ToLowerAscii( filename ) ) {
			return &entry;
		}
	}
	return nullptr;
}

} // namespace

bool IsAllowedRemoteUrl( std::string_view url ) {
	url = TrimAscii( url );
	if ( url.empty() || url.size() >= kMaxDownloadUrlLength ) {
		return false;
	}
	const bool validScheme =
		StartsWithCaseInsensitive( url, "https://" ) ||
		StartsWithCaseInsensitive( url, "http://" ) ||
		StartsWithCaseInsensitive( url, "ftps://" ) ||
		StartsWithCaseInsensitive( url, "ftp://" );
	if ( !validScheme ) {
		return false;
	}
	for ( char ch : url ) {
		const unsigned char u = static_cast<unsigned char>( ch );
		if ( u <= 0x20 || u == 0x7f ) {
			return false;
		}
	}
	return true;
}

std::vector<std::string> ParseMirrorList( std::string_view text ) {
	std::vector<std::string> mirrors;
	std::unordered_set<std::string> seen;
	std::size_t i = 0;
	while ( i < text.size() ) {
		while ( i < text.size() ) {
			const char c = text[i];
			if ( std::isspace( static_cast<unsigned char>( c ) ) ||
				c == ',' || c == ';' || c == '|' || c == '"' || c == '\'' ) {
				++i;
			} else {
				break;
			}
		}
		if ( i >= text.size() ) {
			break;
		}
		const std::size_t start = i;
		while ( i < text.size() ) {
			const char c = text[i];
			if ( std::isspace( static_cast<unsigned char>( c ) ) ||
				c == ',' || c == ';' || c == '|' || c == '"' || c == '\'' ) {
				break;
			}
			++i;
		}
		const std::string_view token = text.substr( start, i - start );
		if ( IsAllowedRemoteUrl( token ) ) {
			std::string item( token );
			if ( seen.insert( item ).second ) {
				mirrors.push_back( std::move( item ) );
			}
		}
	}
	return mirrors;
}

MirrorSource ClassifyMirrorSource( std::string_view url ) {
	url = TrimAscii( url );
	MirrorSource out;
	if ( !IsAllowedRemoteUrl( url ) ) {
		return out;
	}
	out.rawUrl = std::string( url );
	out.normalizedUrl = StripTrailingSlashes( url );
	const ParsedUrl parsed = SplitUrl( url );

	if ( EndsWithCaseInsensitive( parsed.path, "/fnql-manifest.json" ) ||
		EndsWithCaseInsensitive( parsed.path, "/manifest.json" ) ||
		ToLowerAscii( parsed.path ) == "/fnql-manifest.json" ) {
		out.kind = SourceKind::ManifestJson;
		return out;
	}

	// Google Drive URLs
	if ( parsed.host == "drive.google.com" || parsed.host == "drive.usercontent.google.com" ) {
		const std::vector<std::string_view> segs = SplitPathSegments( parsed.path );
		// /drive/folders/<ID> or /drive/u/<n>/folders/<ID>
		for ( std::size_t idx = 0; idx + 1 < segs.size(); ++idx ) {
			if ( segs[idx] == "folders" && IsValidDriveId( segs[idx + 1] ) ) {
				out.kind = SourceKind::GoogleDriveFolder;
				out.driveId = std::string( segs[idx + 1] );
				return out;
			}
		}
		if ( !segs.empty() && ( segs[0] == "embeddedfolderview" || segs[0] == "folderview" ) ) {
			const std::string qid = ExtractQueryParam( parsed.query, "id" );
			if ( IsValidDriveId( qid ) ) {
				out.kind = SourceKind::GoogleDriveFolder;
				out.driveId = qid;
				return out;
			}
		}
		// /file/d/<ID>/...
		for ( std::size_t idx = 0; idx + 1 < segs.size(); ++idx ) {
			if ( segs[idx] == "d" && IsValidDriveId( segs[idx + 1] ) ) {
				out.kind = SourceKind::GoogleDriveFile;
				out.driveId = std::string( segs[idx + 1] );
				return out;
			}
		}
		if ( !segs.empty() && ( segs[0] == "open" || segs[0] == "uc" || segs[0] == "download" ) ) {
			const std::string qid = ExtractQueryParam( parsed.query, "id" );
			if ( IsValidDriveId( qid ) ) {
				out.kind = SourceKind::GoogleDriveFile;
				out.driveId = qid;
				return out;
			}
		}
	}

	// GitHub URLs
	if ( parsed.host == "raw.githubusercontent.com" ||
		parsed.host == "media.githubusercontent.com" ||
		parsed.host == "gist.githubusercontent.com" ) {
		out.kind = SourceKind::GitHubRaw;
		return out;
	}
	if ( parsed.host == "github.com" || parsed.host == "www.github.com" ) {
		const std::vector<std::string_view> segs = SplitPathSegments( parsed.path );
		if ( segs.size() >= 2 ) {
			out.owner = std::string( segs[0] );
			out.repo = std::string( segs[1] );
			if ( EndsWithCaseInsensitive( out.repo, ".git" ) && out.repo.size() > 4 ) {
				out.repo.resize( out.repo.size() - 4 );
			}
			if ( segs.size() >= 3 && segs[2] == "releases" ) {
				out.kind = SourceKind::GitHubReleases;
				if ( segs.size() >= 5 && ( segs[3] == "tag" || segs[3] == "download" ) ) {
					out.branch = std::string( segs[4] );
				} else {
					out.branch = "latest";
				}
				return out;
			}
			out.kind = SourceKind::GitHubRepo;
			if ( segs.size() >= 4 && ( segs[2] == "tree" || segs[2] == "blob" ) ) {
				out.branch = std::string( segs[3] );
				for ( std::size_t idx = 4; idx < segs.size(); ++idx ) {
					if ( !out.subPath.empty() ) {
						out.subPath.push_back( '/' );
					}
					out.subPath += segs[idx];
				}
			}
			return out;
		}
	}

	out.kind = SourceKind::DirectHttps;
	return out;
}

std::string BuildGoogleDriveFileUrl( std::string_view fileId ) {
	if ( !IsValidDriveId( fileId ) ) {
		return {};
	}
	return "https://drive.usercontent.google.com/download?id=" + std::string( fileId ) +
		"&export=download&confirm=t";
}

std::vector<std::string> BuildGoogleDriveFolderListingUrls( std::string_view folderId ) {
	if ( !IsValidDriveId( folderId ) ) {
		return {};
	}
	return {
		"https://drive.google.com/embeddedfolderview?id=" + std::string( folderId ) + "#list",
		"https://drive.google.com/drive/folders/" + std::string( folderId ) + "?usp=sharing"
	};
}

std::vector<DriveEntry> ParseGoogleDriveFolderHtml( std::string_view html ) {
	std::vector<DriveEntry> entries;
	std::unordered_set<std::string> seenIds;

	// Pass 1: embeddedfolderview (<div class="flip-entry" id="entry-<ID>"> ... <div class="flip-entry-title">NAME</div>)
	constexpr std::string_view kEntryPrefix = "id=\"entry-";
	std::size_t pos = 0;
	while ( pos < html.size() ) {
		const std::size_t entryMarker = html.find( kEntryPrefix, pos );
		if ( entryMarker == std::string_view::npos ) {
			break;
		}
		const std::size_t idStart = entryMarker + kEntryPrefix.size();
		const std::size_t idEnd = html.find( '"', idStart );
		if ( idEnd == std::string_view::npos ) {
			break;
		}
		const std::string_view id = html.substr( idStart, idEnd - idStart );
		const std::size_t nextEntry = html.find( "id=\"entry-", idEnd );
		const std::string_view block = nextEntry == std::string_view::npos
			? html.substr( entryMarker )
			: html.substr( entryMarker, nextEntry - entryMarker );

		const std::size_t titleMarker = block.find( "flip-entry-title" );
		if ( IsValidDriveId( id ) && titleMarker != std::string_view::npos ) {
			const std::size_t titleOpen = block.find( '>', titleMarker );
			const std::size_t titleClose = titleOpen == std::string_view::npos
				? std::string_view::npos
				: block.find( "</div>", titleOpen );
			if ( titleOpen != std::string_view::npos && titleClose != std::string_view::npos ) {
				const std::string name = StripHtmlTags( block.substr( titleOpen + 1, titleClose - titleOpen - 1 ) );
				if ( !name.empty() && IsSafeRelativePakPath( name ) && seenIds.insert( std::string( id ) ).second ) {
					const bool isFolder = block.find( "/folders/" ) != std::string_view::npos ||
						( block.find( "folder" ) != std::string_view::npos &&
						  block.find( "/file/d/" ) == std::string_view::npos );
					entries.push_back( DriveEntry{ std::string( id ), name, isFolder } );
				}
			}
		}
		pos = idEnd + 1;
	}

	if ( !entries.empty() ) {
		return entries;
	}

	// Pass 2: standard Drive folder HTML AF_initDataCallback / JSON arrays:
	// ["<ID>",["<PARENT>"],"<NAME>","<MIME_TYPE>"
	// Also handle escaped \" sequences inside AF_initDataCallback strings.
	std::string normalized;
	normalized.reserve( html.size() );
	for ( std::size_t i = 0; i < html.size(); ++i ) {
		if ( html[i] == '\\' && i + 1 < html.size() && html[i + 1] == '"' ) {
			normalized.push_back( '"' );
			++i;
		} else {
			normalized.push_back( html[i] );
		}
	}

	pos = 0;
	while ( pos < normalized.size() ) {
		const std::size_t open = normalized.find( "[\"", pos );
		if ( open == std::string::npos ) {
			break;
		}
		const std::size_t idStart = open + 2;
		const std::size_t idEnd = normalized.find( '"', idStart );
		if ( idEnd == std::string::npos || idEnd - idStart > 128 ) {
			pos = open + 2;
			continue;
		}
		const std::string_view id( normalized.data() + idStart, idEnd - idStart );
		if ( !IsValidDriveId( id ) ) {
			pos = idEnd + 1;
			continue;
		}

		// Expect ",["<parent>"] or ",null,
		std::size_t cursor = idEnd + 1;
		if ( cursor + 2 >= normalized.size() || normalized[cursor] != ',' ) {
			pos = idEnd + 1;
			continue;
		}
		++cursor;
		if ( normalized[cursor] == '[' ) {
			const std::size_t closeParent = normalized.find( ']', cursor );
			if ( closeParent == std::string::npos || closeParent - cursor > 256 ) {
				pos = idEnd + 1;
				continue;
			}
			cursor = closeParent + 1;
		} else if ( normalized.compare( cursor, 4, "null" ) == 0 ) {
			cursor += 4;
		} else {
			pos = idEnd + 1;
			continue;
		}

		if ( cursor + 2 >= normalized.size() || normalized[cursor] != ',' || normalized[cursor + 1] != '"' ) {
			pos = idEnd + 1;
			continue;
		}
		const std::size_t nameStart = cursor + 2;
		const std::size_t nameEnd = normalized.find( '"', nameStart );
		if ( nameEnd == std::string::npos || nameEnd - nameStart > 256 ) {
			pos = idEnd + 1;
			continue;
		}
		const std::string name = normalized.substr( nameStart, nameEnd - nameStart );
		std::string mime;
		if ( nameEnd + 3 < normalized.size() && normalized[nameEnd + 1] == ',' && normalized[nameEnd + 2] == '"' ) {
			const std::size_t mimeStart = nameEnd + 3;
			const std::size_t mimeEnd = normalized.find( '"', mimeStart );
			if ( mimeEnd != std::string::npos && mimeEnd - mimeStart < 128 ) {
				mime = normalized.substr( mimeStart, mimeEnd - mimeStart );
			}
		}

		if ( !mime.empty() && !name.empty() && IsSafeRelativePakPath( name ) &&
			seenIds.insert( std::string( id ) ).second ) {
			const bool isFolder = ( mime == "application/vnd.google-apps.folder" );
			entries.push_back( DriveEntry{ std::string( id ), name, isFolder } );
		}
		pos = nameEnd + 1;
	}

	return entries;
}

std::string ExtractGoogleDriveConfirmUrl( std::string_view html, std::string_view fallbackUrl ) {
	const std::string lower = ToLowerAscii( html );
	if ( lower.find( "<html" ) == std::string::npos && lower.find( "<!doctype" ) == std::string::npos ) {
		return {};
	}

	// Look for <form id="download-form" action="https://drive.usercontent.google.com/download" ...>
	std::size_t formPos = lower.find( "id=\"download-form\"" );
	if ( formPos == std::string::npos ) {
		formPos = lower.find( "action=\"https://drive.usercontent.google.com/download\"" );
	}
	if ( formPos != std::string::npos ) {
		const std::size_t formStart = lower.rfind( "<form", formPos );
		const std::size_t formClose = lower.find( "</form>", formPos );
		if ( formStart != std::string::npos ) {
			const std::size_t openEnd = html.find( '>', formStart );
			if ( openEnd != std::string_view::npos ) {
				std::string action = ExtractAttrValue( html.substr( formStart, openEnd - formStart + 1 ), "action" );
				if ( action.empty() ) {
					action = "https://drive.usercontent.google.com/download";
				}
				const std::string_view formBody = formClose != std::string_view::npos
					? html.substr( openEnd + 1, formClose - openEnd - 1 )
					: html.substr( openEnd + 1 );

				std::string query;
				std::size_t cursor = 0;
				while ( cursor < formBody.size() ) {
					const std::size_t inp = ToLowerAscii( formBody ).find( "<input", cursor );
					if ( inp == std::string_view::npos ) {
						break;
					}
					const std::size_t inpEnd = formBody.find( '>', inp );
					if ( inpEnd == std::string_view::npos ) {
						break;
					}
					const std::string_view tag = formBody.substr( inp, inpEnd - inp + 1 );
					const std::string key = ExtractAttrValue( tag, "name" );
					const std::string val = ExtractAttrValue( tag, "value" );
					if ( !key.empty() ) {
						if ( !query.empty() ) {
							query.push_back( '&' );
						}
						query += UrlEncodeComponent( key ) + "=" + UrlEncodeComponent( val );
					}
					cursor = inpEnd + 1;
				}
				if ( !query.empty() ) {
					const char sep = action.find( '?' ) == std::string::npos ? '?' : '&';
					const std::string full = action + sep + query;
					if ( IsAllowedRemoteUrl( full ) ) {
						return full;
					}
				}
			}
		}
	}

	// Fallback: extract file ID from fallbackUrl and construct confirmed usercontent URL.
	const MirrorSource src = ClassifyMirrorSource( fallbackUrl );
	if ( src.kind == SourceKind::GoogleDriveFile && !src.driveId.empty() ) {
		std::string confirmed = BuildGoogleDriveFileUrl( src.driveId );
		if ( confirmed != fallbackUrl ) {
			return confirmed;
		}
	}

	return {};
}

bool IsGitLfsPointer( std::string_view payload ) {
	return payload.rfind( "version https://git-lfs.github.com/spec/v1", 0 ) == 0;
}

bool ParsePakManifestJson( std::string_view jsonText, PakManifest &out ) {
	out = PakManifest{};
	JsonValue root;
	JsonParser parser( jsonText );
	if ( !parser.Parse( root ) || root.type != JsonType::Object ) {
		return false;
	}

	if ( const JsonValue *schema = root.Find( "schema" ); schema && schema->type == JsonType::Number ) {
		out.schema = static_cast<int>( schema->intVal );
	}
	if ( const JsonValue *gen = root.Find( "generated_at" ); gen && gen->type == JsonType::String ) {
		out.generatedAt = gen->strVal;
	}
	if ( const JsonValue *mirrors = root.Find( "mirrors" ); mirrors && mirrors->type == JsonType::Array ) {
		for ( const JsonValue &m : mirrors->arrVal ) {
			if ( m.type == JsonType::String && IsAllowedRemoteUrl( m.strVal ) ) {
				out.mirrors.push_back( m.strVal );
			}
		}
	}

	const JsonValue *paks = root.Find( "paks" );
	if ( !paks || paks->type != JsonType::Array ) {
		return false;
	}

	for ( const JsonValue &item : paks->arrVal ) {
		if ( item.type != JsonType::Object ) {
			continue;
		}
		const JsonValue *nameVal = item.Find( "name" );
		if ( !nameVal || nameVal->type != JsonType::String || !IsSafeRelativePakPath( nameVal->strVal ) ) {
			continue;
		}

		ManifestPakEntry entry;
		entry.name = NormalizePakName( nameVal->strVal );
		entry.baseName = PakBaseName( entry.name );

		if ( const JsonValue *crc = item.Find( "checksum" ); crc && crc->type == JsonType::Number ) {
			entry.checksum = static_cast<std::int32_t>( crc->intVal );
			entry.hasChecksum = true;
		} else if ( const JsonValue *hex = item.Find( "checksum_hex" ); hex && hex->type == JsonType::String ) {
			const unsigned long parsed = std::strtoul( hex->strVal.c_str(), nullptr, 16 );
			entry.checksum = static_cast<std::int32_t>( static_cast<std::uint32_t>( parsed ) );
			entry.hasChecksum = true;
		}

		if ( const JsonValue *sz = item.Find( "size" ); sz && sz->type == JsonType::Number && sz->intVal >= 0 ) {
			entry.size = static_cast<std::uint64_t>( sz->intVal );
		}
		if ( const JsonValue *dos = item.Find( "dos_date" ); dos && dos->type == JsonType::Number && dos->intVal >= 0 ) {
			entry.dosDate = static_cast<std::uint32_t>( dos->intVal );
		}
		if ( const JsonValue *ver = item.Find( "version" ); ver && ver->type == JsonType::String ) {
			entry.version = ver->strVal;
		}
		if ( const JsonValue *sha = item.Find( "sha256" ); sha && sha->type == JsonType::String ) {
			entry.sha256 = sha->strVal;
		}
		if ( const JsonValue *gid = item.Find( "gdrive_id" ); gid && gid->type == JsonType::String && IsValidDriveId( gid->strVal ) ) {
			entry.gdriveId = gid->strVal;
		}
		if ( const JsonValue *urlVal = item.Find( "url" ); urlVal && urlVal->type == JsonType::String && IsAllowedRemoteUrl( urlVal->strVal ) ) {
			entry.urls.push_back( urlVal->strVal );
		}
		if ( const JsonValue *urlsVal = item.Find( "urls" ); urlsVal && urlsVal->type == JsonType::Array ) {
			for ( const JsonValue &u : urlsVal->arrVal ) {
				if ( u.type == JsonType::String && IsAllowedRemoteUrl( u.strVal ) ) {
					entry.urls.push_back( u.strVal );
				}
			}
		}

		out.paks.push_back( std::move( entry ) );
	}

	return true;
}

const ManifestPakEntry *FindManifestPak( const PakManifest &manifest, std::string_view remoteName ) {
	const std::string targetFull = NormalizePakKey( remoteName );
	const std::string targetBase = ToLowerAscii( PakBaseName( targetFull ) );

	for ( const ManifestPakEntry &entry : manifest.paks ) {
		if ( ToLowerAscii( entry.name ) == targetFull ) {
			return &entry;
		}
	}
	for ( const ManifestPakEntry &entry : manifest.paks ) {
		if ( ToLowerAscii( entry.baseName ) == targetBase ) {
			return &entry;
		}
	}
	return nullptr;
}

std::vector<std::string> BuildCandidateUrlsForFile(
	std::string_view remoteName,
	const std::vector<std::string> &mirrors,
	const std::unordered_map<std::string, std::vector<DriveEntry>> &driveFolderCache,
	const PakManifest *manifest,
	const std::int32_t *expectedChecksum ) {
	std::vector<std::string> urls;
	std::unordered_set<std::string> seen;

	if ( !IsSafeRelativePakPath( remoteName ) ) {
		return urls;
	}

	const std::string normalizedRemote = NormalizePakName( remoteName );
	const std::string baseName = PakBaseName( normalizedRemote );
	const std::size_t slash = normalizedRemote.find( '/' );
	const std::string gameDir = slash != std::string::npos ? normalizedRemote.substr( 0, slash ) : std::string();

	// 1. Explicit manifest entry URLs (when checksum matches expectation or none was specified)
	if ( manifest ) {
		if ( const ManifestPakEntry *entry = FindManifestPak( *manifest, normalizedRemote ) ) {
			const bool checksumAcceptable = !expectedChecksum || !entry->hasChecksum ||
				entry->checksum == *expectedChecksum;
			if ( checksumAcceptable ) {
				for ( const std::string &u : entry->urls ) {
					const MirrorSource src = ClassifyMirrorSource( u );
					if ( src.kind == SourceKind::GoogleDriveFile ) {
						AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( src.driveId ) );
					} else {
						AppendUniqueUrl( urls, seen, u );
					}
				}
				if ( !entry->gdriveId.empty() ) {
					AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( entry->gdriveId ) );
				}
			}
		}
	}

	// Merge caller mirrors + manifest mirrors
	std::vector<std::string> combinedMirrors = mirrors;
	if ( manifest ) {
		for ( const std::string &m : manifest->mirrors ) {
			combinedMirrors.push_back( m );
		}
	}

	// 2. Expand each mirror according to its source type
	for ( const std::string &mirrorUrl : combinedMirrors ) {
		const MirrorSource src = ClassifyMirrorSource( mirrorUrl );
		switch ( src.kind ) {
			case SourceKind::DirectHttps:
				AppendDirectMirrorCandidates( urls, seen, src.rawUrl, normalizedRemote, baseName );
				break;

			case SourceKind::GoogleDriveFile:
				AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( src.driveId ) );
				break;

			case SourceKind::GoogleDriveFolder: {
				const auto folderIt = driveFolderCache.find( src.driveId );
				if ( folderIt != driveFolderCache.end() ) {
					// Check subfolder matching gameDir first if known (e.g. "afterlive")
					if ( !gameDir.empty() ) {
						if ( const DriveEntry *sub = LookupDriveEntry( folderIt->second, gameDir, true ) ) {
							const auto subIt = driveFolderCache.find( sub->id );
							if ( subIt != driveFolderCache.end() ) {
								if ( const DriveEntry *file = LookupDriveEntry( subIt->second, baseName, false ) ) {
									AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( file->id ) );
								}
							}
						}
					}
					if ( const DriveEntry *file = LookupDriveEntry( folderIt->second, baseName, false ) ) {
						AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( file->id ) );
					}
				}
				break;
			}

			case SourceKind::GitHubRepo:
				if ( !src.branch.empty() ) {
					AppendGitHubBranchCandidates( urls, seen, src, src.branch, normalizedRemote, baseName );
				} else {
					AppendGitHubBranchCandidates( urls, seen, src, "main", normalizedRemote, baseName );
					AppendGitHubBranchCandidates( urls, seen, src, "master", normalizedRemote, baseName );
					AppendUniqueUrl( urls, seen,
						"https://github.com/" + UrlEncodeComponent( src.owner ) + "/" +
						UrlEncodeComponent( src.repo ) + "/releases/latest/download/" +
						UrlEncodeComponent( baseName ) );
				}
				break;

			case SourceKind::GitHubReleases: {
				const std::string tag = src.branch.empty() ? "latest" : src.branch;
				const std::string path = ( tag == "latest" )
					? "/releases/latest/download/"
					: "/releases/download/" + UrlEncodeComponent( tag ) + "/";
				AppendUniqueUrl( urls, seen,
					"https://github.com/" + UrlEncodeComponent( src.owner ) + "/" +
					UrlEncodeComponent( src.repo ) + path + UrlEncodeComponent( baseName ) );
				break;
			}

			case SourceKind::GitHubRaw:
				AppendDirectMirrorCandidates( urls, seen, src.rawUrl, normalizedRemote, baseName );
				break;

			case SourceKind::ManifestJson:
			case SourceKind::Invalid:
				break;
		}
	}

	return urls;
}

std::vector<std::string> BuildManifestCandidateUrls(
	std::string_view explicitManifestUrl,
	const std::vector<std::string> &mirrors,
	const std::unordered_map<std::string, std::vector<DriveEntry>> &driveFolderCache ) {
	std::vector<std::string> urls;
	std::unordered_set<std::string> seen;

	if ( !explicitManifestUrl.empty() ) {
		const MirrorSource explicitSrc = ClassifyMirrorSource( explicitManifestUrl );
		if ( explicitSrc.kind == SourceKind::GoogleDriveFile ) {
			AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( explicitSrc.driveId ) );
		} else if ( explicitSrc.kind == SourceKind::GitHubRepo ) {
			if ( !explicitSrc.branch.empty() ) {
				AppendGitHubBranchCandidates( urls, seen, explicitSrc, explicitSrc.branch,
					"fnql-manifest.json", "fnql-manifest.json" );
			} else {
				AppendGitHubBranchCandidates( urls, seen, explicitSrc, "main",
					"fnql-manifest.json", "fnql-manifest.json" );
				AppendGitHubBranchCandidates( urls, seen, explicitSrc, "master",
					"fnql-manifest.json", "fnql-manifest.json" );
			}
		} else if ( explicitSrc.kind != SourceKind::Invalid ) {
			AppendUniqueUrl( urls, seen, std::string( TrimAscii( explicitManifestUrl ) ) );
		}
	}

	for ( const std::string &mirrorUrl : mirrors ) {
		const MirrorSource src = ClassifyMirrorSource( mirrorUrl );
		switch ( src.kind ) {
			case SourceKind::ManifestJson:
				AppendUniqueUrl( urls, seen, src.rawUrl );
				break;
			case SourceKind::DirectHttps:
			case SourceKind::GitHubRaw:
				if ( src.rawUrl.find( "%1" ) == std::string::npos ) {
					AppendUniqueUrl( urls, seen, src.normalizedUrl + "/fnql-manifest.json" );
				}
				break;
			case SourceKind::GoogleDriveFolder: {
				const auto it = driveFolderCache.find( src.driveId );
				if ( it != driveFolderCache.end() ) {
					if ( const DriveEntry *manifestFile = LookupDriveEntry( it->second, "fnql-manifest.json", false ) ) {
						AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( manifestFile->id ) );
					} else if ( const DriveEntry *alt = LookupDriveEntry( it->second, "manifest.json", false ) ) {
						AppendUniqueUrl( urls, seen, BuildGoogleDriveFileUrl( alt->id ) );
					}
				}
				break;
			}
			case SourceKind::GitHubRepo:
				if ( !src.branch.empty() ) {
					AppendGitHubBranchCandidates( urls, seen, src, src.branch,
						"fnql-manifest.json", "fnql-manifest.json" );
				} else {
					AppendGitHubBranchCandidates( urls, seen, src, "main",
						"fnql-manifest.json", "fnql-manifest.json" );
					AppendGitHubBranchCandidates( urls, seen, src, "master",
						"fnql-manifest.json", "fnql-manifest.json" );
				}
				break;
			case SourceKind::GitHubReleases: {
				const std::string tag = src.branch.empty() ? "latest" : src.branch;
				const std::string path = ( tag == "latest" )
					? "/releases/latest/download/"
					: "/releases/download/" + UrlEncodeComponent( tag ) + "/";
				AppendUniqueUrl( urls, seen,
					"https://github.com/" + UrlEncodeComponent( src.owner ) + "/" +
					UrlEncodeComponent( src.repo ) + path + "fnql-manifest.json" );
				break;
			}
			case SourceKind::GoogleDriveFile:
			case SourceKind::Invalid:
				break;
		}
	}

	return urls;
}

std::string NormalizePakName( std::string_view name ) {
	std::string out( TrimAscii( name ) );
	for ( char &ch : out ) {
		if ( ch == '\\' ) {
			ch = '/';
		}
	}
	if ( out.empty() ) {
		return out;
	}
	if ( !EndsWithCaseInsensitive( out, ".pk3" ) && !EndsWithCaseInsensitive( out, ".pak" ) ) {
		out += ".pk3";
	}
	return out;
}

std::string PakBaseName( std::string_view name ) {
	const std::size_t slash = name.find_last_of( "/\\" );
	if ( slash == std::string_view::npos ) {
		return std::string( name );
	}
	return std::string( name.substr( slash + 1 ) );
}

std::vector<PakSyncFinding> EvaluatePakSync(
	const std::vector<PakVersionSnapshot> &clientPaks,
	const std::vector<PakVersionSnapshot> &serverPaks,
	const PakManifest *manifest ) {
	std::vector<PakSyncFinding> findings;
	std::unordered_map<std::string, std::size_t> indexByKey;

	auto getOrCreate = [&]( std::string_view rawName ) -> PakSyncFinding & {
		const std::string normalized = NormalizePakName( rawName );
		const std::string key = ToLowerAscii( normalized );
		const auto it = indexByKey.find( key );
		if ( it != indexByKey.end() ) {
			return findings[it->second];
		}
		indexByKey.emplace( key, findings.size() );
		PakSyncFinding finding;
		finding.name = normalized;
		findings.push_back( std::move( finding ) );
		return findings.back();
	};

	for ( const PakVersionSnapshot &srv : serverPaks ) {
		if ( !srv.present ) {
			continue;
		}
		PakSyncFinding &f = getOrCreate( srv.name );
		f.hasServer = true;
		f.serverChecksum = srv.checksum;
		f.serverDosDate = srv.dosDate;
	}

	for ( const PakVersionSnapshot &cli : clientPaks ) {
		if ( !cli.present ) {
			continue;
		}
		PakSyncFinding &f = getOrCreate( cli.name );
		f.hasClient = true;
		f.clientChecksum = cli.checksum;
		f.clientDosDate = cli.dosDate;
	}

	if ( manifest ) {
		for ( PakSyncFinding &f : findings ) {
			if ( const ManifestPakEntry *m = FindManifestPak( *manifest, f.name ) ) {
				f.hasManifest = true;
				f.manifestChecksum = m->checksum;
				f.manifestDosDate = m->dosDate;
			}
		}
	}

	for ( PakSyncFinding &f : findings ) {
		if ( f.hasManifest ) {
			const bool serverMatchesManifest = !f.hasServer || f.serverChecksum == f.manifestChecksum;
			const bool clientMatchesManifest = f.hasClient && f.clientChecksum == f.manifestChecksum;
			if ( f.hasServer && !serverMatchesManifest ) {
				f.verdict = PakSyncVerdict::ServerOutdated;
			} else if ( !f.hasClient && f.hasServer ) {
				f.verdict = PakSyncVerdict::ClientMissing;
			} else if ( f.hasClient && !clientMatchesManifest ) {
				f.verdict = PakSyncVerdict::ClientOutdated;
			} else {
				f.verdict = PakSyncVerdict::UpToDate;
			}
			continue;
		}

		if ( f.hasServer && !f.hasClient ) {
			f.verdict = PakSyncVerdict::ClientMissing;
		} else if ( f.hasServer && f.hasClient ) {
			if ( f.clientChecksum == f.serverChecksum ) {
				f.verdict = PakSyncVerdict::UpToDate;
			} else if ( f.clientDosDate != 0 && f.serverDosDate != 0 ) {
				if ( f.clientDosDate < f.serverDosDate ) {
					f.verdict = PakSyncVerdict::ClientOutdated;
				} else if ( f.clientDosDate > f.serverDosDate ) {
					f.verdict = PakSyncVerdict::ServerOutdated;
				} else {
					f.verdict = PakSyncVerdict::ChecksumMismatch;
				}
			} else {
				f.verdict = PakSyncVerdict::ChecksumMismatch;
			}
		} else if ( f.hasClient && !f.hasServer ) {
			f.verdict = PakSyncVerdict::ClientAhead;
		}
	}

	return findings;
}

const char *PakSyncVerdictLabel( PakSyncVerdict verdict ) {
	switch ( verdict ) {
		case PakSyncVerdict::UpToDate: return "UP_TO_DATE";
		case PakSyncVerdict::ClientMissing: return "CLIENT_MISSING";
		case PakSyncVerdict::ClientOutdated: return "CLIENT_OUTDATED";
		case PakSyncVerdict::ServerOutdated: return "SERVER_OUTDATED";
		case PakSyncVerdict::ClientAhead: return "CLIENT_EXTRA";
		case PakSyncVerdict::ChecksumMismatch: return "MISMATCH";
		case PakSyncVerdict::MirrorMissing: return "MIRROR_MISSING";
	}
	return "UNKNOWN";
}

std::string FormatDosDate( std::uint32_t dosDate ) {
	if ( dosDate == 0 ) {
		return "unknown";
	}
	const unsigned int year = ( ( dosDate >> 25 ) & 0x7fu ) + 1980u;
	const unsigned int month = ( dosDate >> 21 ) & 0x0fu;
	const unsigned int day = ( dosDate >> 16 ) & 0x1fu;
	const unsigned int hour = ( dosDate >> 11 ) & 0x1fu;
	const unsigned int minute = ( dosDate >> 5 ) & 0x3fu;
	const unsigned int sec = ( dosDate & 0x1fu ) * 2u;
	char buf[32];
	std::snprintf( buf, sizeof( buf ), "%04u-%02u-%02u %02u:%02u:%02u",
		year, month, day, hour, minute, sec );
	return std::string( buf );
}

std::string FormatChecksumHex( std::int32_t checksum ) {
	char buf[16];
	std::snprintf( buf, sizeof( buf ), "0x%08x", static_cast<unsigned int>( checksum ) );
	return std::string( buf );
}

} // namespace fnql::dl
