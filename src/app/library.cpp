/**
 *    Name:         library.cpp
 *    Description:  chevoz's game library (#90): the folders the user picked, scanned in the background for discs
 *                  identified by their IP.BIN, cached so a second start opens no disc, and what the user did with
 *                  each game (favourite, time played, last played).
 *    Version:      0.2.3
 *    Created:      29-11-2026
 *    Modified:     28-12-2026 (0.2.3: a spoilt cache line is skipped, #374), 27-12-2026 (0.2.2: a cover.png beside a game, #368), 27-12-2026 (0.2.1: paths taken as UTF-8, #356), 16-12-2026 (0.2.0: folders linked into a root are walked, each folder and file once by its real path, #282)
 *    Author:       Sebastian Toyos
 */
#include "app/library.h"
#include "machine/host_text.h"
#include "machine/machine.h"
#include "cd/cd.h"

#include <cstdio>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace saturn
{
namespace app
{
	// The library's files in the data folder (library.h), the cache's first line (a cache of another layout is read
	// as none, so the discs are read again rather than misread), the separators of the key and of a cue's FILEs
	// (, the unit separator, is in no path), the extensions the scan takes.
	static const char* CACHE_NAME = "library-cache.tsv";
	static const char* STATE_NAME = "library-state.tsv";
	static const char* FRAMES_DIR = "frames";
	static const char* COVERS_DIR = "covers";
	static const char* CACHE_VERSION = "saturn-library-cache 2";   // 2: the disc paths in UTF-8 (#356)

	// The whole of `text` as a number of `value`'s type; false when it isn't one or doesn't fit.
	template<class T> static bool parseNumber(const std::string& text, T& value)
	{
		const char* const end = text.data() + text.size();
		const std::from_chars_result r = std::from_chars(text.data(), end, value);
		return r.ec == std::errc() && r.ptr == end;
	}

	static const char* KEY_SEP = "|";
	static const char* FILE_SEP = "\x1f";
	static const char* PICTURE_PNG = ".png";
	static const char* PICTURE_JPG = ".jpg";
	static const char* PICTURE_JPEG = ".jpeg";
	static const char* EXT_CUE = ".cue";
	static const char* EXT_ISO = ".iso";
	static const char* EXT_BIN = ".bin";
	static const char* EXT_IMG = ".img";
	static const char* EXT_CHD = ".chd";   // #89: the loader mounts a CD CHD as the .cue and .bin it came from
	static const char* COVER_DIR_NAME = "covers";
	static const char* COVER_NAME = "cover";       // the picture of the only game of its folder
	static const char* PNG_EXT = ".png";

	std::string Disc::key() const
	{
		return product + KEY_SEP + version + KEY_SEP + device + KEY_SEP + title;
	}

	std::string Disc::fileKey() const
	{
		std::string k = key();
		for(char& c : k)
			if(!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-'))
				c = '_';
		return k;
	}

	PictureSource Disc::pictureSource() const
	{
		if(!userPicture.empty()) return PictureSource::USER;
		if(frameExists) return PictureSource::FRAME;
		if(coverExists) return PictureSource::DOWNLOADED;
		return PictureSource::NONE;
	}

	std::string Disc::picture() const
	{
		PictureSource s = pictureSource();
		if(s == PictureSource::USER) return userPicture;
		if(s == PictureSource::FRAME) return framePicture;
		if(s == PictureSource::DOWNLOADED) return coverPicture;
		return "";
	}

	Library::Library(const std::string& dataDir) : dataDir(dataDir)
	{
		std::error_code ec;
		fs::create_directories(pathFromUtf8(dataDir) / FRAMES_DIR, ec);
		fs::create_directories(pathFromUtf8(dataDir) / COVERS_DIR, ec);
		loadState();
	}

	Library::~Library()
	{
		quit = true;
		if(worker.joinable()) worker.join();
	}

	void Library::loadState()
	{
		std::ifstream f(pathFromUtf8(dataDir) / STATE_NAME);
		if(!f) return;
		std::string line;
		while(std::getline(f, line))
		{
			if(!line.empty() && line.back() == '\r') line.pop_back();
			// Split on tabs: a key may hold a space (a product number's), which >> would split.
			std::vector<std::string> fields;
			std::istringstream ss(line);
			for(std::string field; std::getline(ss, field, '	'); ) fields.push_back(field);
			if(fields.size() == 4)
			{
				const std::string& key = fields[0];
				const int fav = std::atoi(fields[1].c_str());
				const int64_t played = std::atoll(fields[2].c_str()), last = std::atoll(fields[3].c_str());
				DiscState st;
				st.favourite = (fav != 0);
				st.playedSeconds = played;
				st.lastPlayed = last;
				states[key] = st;
			}
		}
	}

	bool Library::saveState() const
	{
		std::ofstream f(pathFromUtf8(dataDir) / STATE_NAME, std::ios::trunc);
		if(!f) return false;
		for(const auto& [key, st] : states)
			f << key << "\t" << (st.favourite ? "1" : "0") << "\t" << st.playedSeconds << "\t" << st.lastPlayed << "\n";
		return (bool)f;
	}

	DiscState Library::state(const std::string& key) const
	{
		std::lock_guard<std::mutex> guard(lock);
		auto it = states.find(key);
		if(it != states.end()) return it->second;
		return DiscState();
	}

	void Library::setFavourite(const std::string& key, bool on)
	{
		{
			std::lock_guard<std::mutex> guard(lock);
			states[key].favourite = on;
		}
		saveState();
	}

	void Library::addPlayed(const std::string& key, int64_t seconds, int64_t now)
	{
		{
			std::lock_guard<std::mutex> guard(lock);
			auto& st = states[key];
			st.playedSeconds += seconds;
			st.lastPlayed = now;
		}
		saveState();
	}

	void Library::frameWritten(const std::string& key)
	{
		std::lock_guard<std::mutex> guard(lock);
		for(Disc& d : found)
			if(d.key() == key) d.frameExists = true;
	}

	void Library::coverWritten(const std::string& key)
	{
		std::lock_guard<std::mutex> guard(lock);
		for(Disc& d : found)
			if(d.key() == key) d.coverExists = true;
	}

	void Library::scan()
	{
		if(worker.joinable())
		{
			quit = true;
			worker.join();
		}
		quit = false;
		busy = true;
		{
			std::lock_guard<std::mutex> guard(lock);
			found.clear();
		}
		opened = 0;
		cached = 0;
		worker = std::thread(&Library::run, this, folders);
	}

	struct ScopeGuard
	{
		std::function<void()> fn;
		~ScopeGuard() { fn(); }
	};

	// The grid's order: by title, letter by letter whatever the case, then by the exact title, then by the path. The
	// IP.BIN titles mix cases ("Sonic 3D Blast" among "STREET FIGHTER ALPHA"), and a plain compare put every capital
	// before every small letter: Sonic came after Street Fighter in the gallery (seen with the pad script, 30-11-2026).
	static bool titleBefore(const Disc& a, const Disc& b)
	{
		const size_t n = std::min(a.title.size(), b.title.size());
		for(size_t i = 0; i < n; i++)
		{
			const int x = std::tolower(static_cast<unsigned char>(a.title[i])), y = std::tolower(static_cast<unsigned char>(b.title[i]));
			if(x != y) return x < y;
		}
		if(a.title.size() != b.title.size()) return a.title.size() < b.title.size();
		return a.title != b.title ? a.title < b.title : a.path < b.path;
	}

	void Library::run(std::vector<std::string> roots)
	{
		ScopeGuard guard{[&] { busy = false; }};

		// a. Read the cache
		struct CacheEntry
		{
			uint64_t size;
			int64_t mtime;
			std::string trackFile;
			uint64_t trackSize;
			int64_t trackMtime;
			bool saturn;
			std::vector<std::string> files;
			std::string product, version, date, device, region, peripherals, maker, title;
		};
		std::map<std::string, CacheEntry> cache;
		{
			std::ifstream f(pathFromUtf8(dataDir) / CACHE_NAME);
			if(f)
			{
				std::string line;
				if(std::getline(f, line) && line == CACHE_VERSION)
				{
					while(std::getline(f, line))
					{
						if(!line.empty() && line.back() == '\r') line.pop_back();
						std::vector<std::string> fields;
						std::string cur;
						for(char c : line)
						{
							if(c == '\t') { fields.push_back(cur); cur.clear(); }
							else cur += c;
						}
						fields.push_back(cur);
						if(fields.size() < 16) continue;
						// A line another version wrote or a write cut short: its disc is read again (#374). An exception
						// here, on the scan's thread, would end the program.
						CacheEntry e;
						if(!parseNumber(fields[1], e.size) || !parseNumber(fields[2], e.mtime) || !parseNumber(fields[4], e.trackSize) ||
							!parseNumber(fields[5], e.trackMtime)) continue;
						e.trackFile = fields[3];
						e.saturn = (fields[6] == "1");
						if(!fields[7].empty())
						{
							std::istringstream ss(fields[7]);
							std::string file;
							while(std::getline(ss, file, '\x1f')) e.files.push_back(file);
						}
						e.product = fields[8];
						e.version = fields[9];
						e.date = fields[10];
						e.device = fields[11];
						e.region = fields[12];
						e.peripherals = fields[13];
						e.maker = fields[14];
						e.title = fields[15];
						cache[fields[0]] = e;
					}
				}
			}
		}

		// b. Walk roots
		struct FileEntry { uint64_t size; int64_t mtime; };
		std::map<std::string, FileEntry> listing;
		std::vector<std::string> cues;
		std::vector<std::string> images;
		std::map<std::pair<std::string, std::string>, std::string> picturesBeside;
		std::map<std::string, std::string> picturesCovers;

		// A file's key is its real path: the links resolved, so a disc reached by two paths (a folder linked inside a
		// root it is already in, a linked file, two roots of which one holds the other) is one disc, and the listing,
		// the cache and a cue's files all name it the same way (#282). A path that can't be resolved keeps its
		// absolute form, as before.
		// Every path of a disc here is UTF-8 (utf8Of, #356): a name the ANSI code page can't write is listed like any
		// other.
		auto realKey = [](const fs::path& path)
		{
			std::error_code kec;
			const fs::path absolute = fs::absolute(path, kec);
			const fs::path real = fs::weakly_canonical(absolute, kec);
			return utf8Of((kec ? absolute : real).lexically_normal());
		};
		// The folders the walk has gone into, by their real path. Links to folders are followed (the user's games
		// linked into a library folder, #282), and a folder already entered is not entered again: a link to an
		// ancestor ends there instead of looping, and a folder reached by two paths is walked once.
		std::set<std::string> entered;

		for(const std::string& root : roots)
		{
			if(quit) break;
			if(!entered.insert(realKey(pathFromUtf8(root))).second) continue;
			std::error_code ec;
			fs::recursive_directory_iterator it(pathFromUtf8(root),
				fs::directory_options::skip_permission_denied | fs::directory_options::follow_directory_symlink, ec);
			if(ec) continue;
			fs::recursive_directory_iterator end;
			while(it != end)
			{
				if(quit) break;
				std::error_code fec;
				fs::file_status st = it->status(fec);
				if(!fec && fs::is_directory(st))
				{
					if(!entered.insert(realKey(it->path())).second) it.disable_recursion_pending();
				}
				else if(!fec && fs::is_regular_file(st))
				{
					fs::path p = it->path();
					std::string normal = realKey(p);
					// A disc file already listed by another path (a linked file) is not a second candidate.
					const bool seen = listing.count(normal) != 0;
					uint64_t sz = 0;
					int64_t mt = 0;
					std::error_code szec, mtec;
					sz = it->file_size(szec);
					if(!szec)
					{
						auto t = it->last_write_time(mtec);
						if(!mtec) mt = t.time_since_epoch().count();
					}
					listing[normal] = {sz, mt};

					std::string ext = utf8Of(p.extension());
					for(char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					std::string stem = utf8Of(p.stem());
					std::string stemLower = stem;
					for(char& c : stemLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					std::string parent = utf8Of(p.parent_path().lexically_normal());

					if(ext == PICTURE_PNG || ext == PICTURE_JPG || ext == PICTURE_JPEG)
					{
						const std::string picture = utf8Of(p);
						picturesBeside[{parent, stemLower}] = picture;
						std::string parentName = utf8Of(p.parent_path().filename());
						std::string parentNameLower = parentName;
						for(char& c : parentNameLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
						if(parentNameLower == COVER_DIR_NAME)
							picturesCovers[stemLower] = picture;
					}
					else if(seen)
						;
					else if(ext == EXT_CUE)
						cues.push_back(utf8Of(p));
					else if(ext == EXT_ISO || ext == EXT_BIN || ext == EXT_IMG || ext == EXT_CHD)
						images.push_back(utf8Of(p));
				}
				it.increment(fec);
				if(fec) break;
			}
		}

		// d, e, f. Each candidate from the cache when its file (and a cue's track file) is unchanged, else read; a
		// Saturn disc becomes a Disc either way. The cues go first, so the files they use are known before the loose
		// images: a cue's track .bin is not a disc of its own.
		std::vector<std::string> cachePaths;
		std::vector<CacheEntry> cacheEntries;
		std::set<std::string> referenced;
		auto trim = [](std::string s)
		{
			while(!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
			return s;
		};
		auto process = [&](const std::string& path)
		{
			const std::string normal = realKey(pathFromUtf8(path));
			CacheEntry entry{};
			bool known = false;
			auto it = cache.find(normal);
			auto lit = listing.find(normal);
			if(it != cache.end() && lit != listing.end() && lit->second.size == it->second.size && lit->second.mtime == it->second.mtime)
			{
				bool trackOk = true;
				if(!it->second.trackFile.empty() && it->second.trackFile != path)
				{
					auto tit = listing.find(realKey(pathFromUtf8(it->second.trackFile)));
					trackOk = tit != listing.end() && tit->second.size == it->second.trackSize && tit->second.mtime == it->second.trackMtime;
				}
				if(trackOk)
				{
					entry = it->second;
					known = true;
					if(entry.saturn) cached++;
				}
			}
			if(!known)
			{
				if(lit != listing.end()) { entry.size = lit->second.size; entry.mtime = lit->second.mtime; }
				try
				{
					machine::DiscPeek peek = machine::peekDisc(pathFromUtf8(path));
					opened += peek.filesOpened;
					entry.trackFile = peek.trackFile;
					entry.files = peek.files;
					auto tit = listing.find(realKey(pathFromUtf8(peek.trackFile)));
					if(tit != listing.end()) { entry.trackSize = tit->second.size; entry.trackMtime = tit->second.mtime; }
					const CdReader::HeaderGame* h = peek.reader ? peek.reader->info() : nullptr;
					if(h && peek.reader->rootDir)
					{
						entry.saturn = true;
						entry.product = trim(h->productNumber);
						entry.version = trim(h->version);
						entry.date = trim(h->date);
						entry.device = trim(h->device);
						entry.region = trim(h->region);
						entry.peripherals = trim(h->peripherals);
						entry.maker = trim(h->maker);
						entry.title = trim(h->title);
					}
				}
				catch(const std::exception&)
				{
					// The file could not be opened or read (a DiscError, or another failure): not cached, so the next
					// start tries it again instead of taking it as "not a disc" for good.
					return;
				}
			}
			for(const std::string& f : entry.files) referenced.insert(realKey(pathFromUtf8(f)));
			cachePaths.push_back(normal);
			cacheEntries.push_back(entry);
			if(!entry.saturn) return;

			Disc d;
			d.path = path;
			d.trackFile = entry.trackFile;
			d.files = entry.files;
			d.size = entry.size;
			d.mtime = entry.mtime;
			d.trackSize = entry.trackSize;
			d.trackMtime = entry.trackMtime;
			d.product = entry.product;
			d.version = entry.version;
			d.date = entry.date;
			d.device = entry.device;
			d.region = entry.region;
			d.peripherals = entry.peripherals;
			d.maker = entry.maker;
			d.title = entry.title;
			// The user's picture: named as the disc, beside it, or in a covers folder.
			const fs::path discPath = pathFromUtf8(path);
			std::string stemLower = utf8Of(discPath.stem());
			for(char& c : stemLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			auto pit = picturesBeside.find({utf8Of(discPath.parent_path().lexically_normal()), stemLower});
			if(pit != picturesBeside.end()) d.userPicture = pit->second;
			else
			{
				auto cit = picturesCovers.find(stemLower);
				if(cit != picturesCovers.end()) d.userPicture = cit->second;
			}
			const std::string fk = d.fileKey();
			d.framePicture = dataDir + FRAMES_DIR + "/" + fk + PNG_EXT;
			d.coverPicture = dataDir + COVERS_DIR + "/" + fk + PNG_EXT;
			std::error_code ec;
			d.frameExists = fs::exists(pathFromUtf8(d.framePicture), ec);
			d.coverExists = fs::exists(pathFromUtf8(d.coverPicture), ec);
			std::lock_guard<std::mutex> guard(lock);
			auto pos = std::upper_bound(found.begin(), found.end(), d, titleBefore);
			found.insert(pos, d);
		};
		for(const std::string& cue : cues)
		{
			if(quit) break;
			process(cue);
		}
		for(const std::string& img : images)
		{
			if(quit) break;
			if(referenced.count(realKey(pathFromUtf8(img))) == 0) process(img);
		}

		// The picture named cover beside a disc is the folder's game's (#368): a disc of several has one product number
		// or one title. In a folder with several games it would be on all of them, so it is nobody's. A picture named as
		// the disc comes first.
		{
			std::lock_guard<std::mutex> guard(lock);
			std::map<std::string, std::vector<Disc*>> folders;
			for(Disc& d : found) folders[utf8Of(pathFromUtf8(d.path).parent_path().lexically_normal())].push_back(&d);
			for(auto& [folder, discs] : folders)
			{
				auto cover = picturesBeside.find({folder, COVER_NAME});
				if(cover == picturesBeside.end()) continue;
				const Disc& first = *discs[0];
				bool sameProduct = !first.product.empty(), sameTitle = !first.title.empty();
				for(const Disc* d : discs)
				{
					sameProduct = sameProduct && d->product == first.product;
					sameTitle = sameTitle && d->title == first.title;
				}
				if(discs.size() > 1 && !sameProduct && !sameTitle) continue;
				for(Disc* d : discs)
					if(d->userPicture.empty()) d->userPicture = cover->second;
			}
		}

		// g. Write cache
		if(!quit)
		{
			fs::path tmp = pathFromUtf8(dataDir) / CACHE_NAME;
			tmp += ".tmp";
			std::ofstream f(tmp, std::ios::trunc);
			if(f)
			{
				f << CACHE_VERSION << "\n";
				auto sanitize = [](std::string s) {
					for(char& c : s)
						if(c == '\t' || c == '\r' || c == '\n') c = ' ';
					return s;
				};
				for(size_t i = 0; i < cachePaths.size(); i++)
				{
					const auto& e = cacheEntries[i];
					std::string filesStr;
					for(size_t j = 0; j < e.files.size(); j++)
					{
						if(j) filesStr += FILE_SEP;
						filesStr += sanitize(e.files[j]);
					}
					f << sanitize(cachePaths[i]) << "\t" << e.size << "\t" << e.mtime << "\t"
					  << sanitize(e.trackFile) << "\t" << e.trackSize << "\t" << e.trackMtime << "\t"
					  << (e.saturn ? "1" : "0") << "\t" << filesStr << "\t"
					  << sanitize(e.product) << "\t" << sanitize(e.version) << "\t" << sanitize(e.date) << "\t"
					  << sanitize(e.device) << "\t" << sanitize(e.region) << "\t" << sanitize(e.peripherals) << "\t"
					  << sanitize(e.maker) << "\t" << sanitize(e.title) << "\n";
				}
				f.close();
				std::error_code ec;
				fs::rename(tmp, pathFromUtf8(dataDir) / CACHE_NAME, ec);
			}
		}
	}

	std::vector<Disc> Library::discs() const
	{
		std::lock_guard<std::mutex> guard(lock);
		return found;
	}

	std::string playedText(int64_t seconds)
	{
		char text[32];
		const int64_t minutes = seconds / 60;
		if(seconds >= 3600)
			std::snprintf(text, sizeof text, "%lld h %02lld", (long long)(seconds / 3600), (long long)(minutes % 60));
		else std::snprintf(text, sizeof text, "%lld min", (long long)minutes);
		return text;
	}
}
}
