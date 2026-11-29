/**
 *    Name:         library.cpp
 *    Description:  saturn's game library (#263): the folders the user picked, scanned in the background for discs
 *                  identified by their IP.BIN, cached so a second start opens no disc, and what the user did with
 *                  each game (favourite, time played, last played).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/library.h"
#include "machine/machine.h"
#include "cd/cd.h"

#include <algorithm>
#include <cctype>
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
	static const char* INI_NAME = "library.ini";
	static const char* CACHE_NAME = "library-cache.tsv";
	static const char* STATE_NAME = "library-state.tsv";
	static const char* FRAMES_DIR = "frames";
	static const char* COVERS_DIR = "covers";
	static const char* CACHE_VERSION = "saturn-library-cache 1";
	static const char* KEY_SEP = "|";
	static const char* FILE_SEP = "\x1f";
	static const char* PICTURE_PNG = ".png";
	static const char* PICTURE_JPG = ".jpg";
	static const char* PICTURE_JPEG = ".jpeg";
	static const char* EXT_CUE = ".cue";
	static const char* EXT_ISO = ".iso";
	static const char* EXT_BIN = ".bin";
	static const char* EXT_IMG = ".img";
	static const char* EXT_CHD = ".chd";   // #262: the loader mounts a CD CHD as the .cue and .bin it came from
	static const char* COVER_DIR_NAME = "covers";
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
		fs::create_directories(fs::path(dataDir) / FRAMES_DIR, ec);
		fs::create_directories(fs::path(dataDir) / COVERS_DIR, ec);
		loadState();
	}

	Library::~Library()
	{
		quit = true;
		if(worker.joinable()) worker.join();
	}

	void Library::loadSettings()
	{
		folders.clear();
		downloads = false;
		bios.clear();
		std::ifstream f(fs::path(dataDir) / INI_NAME);
		if(!f) return;
		std::string line;
		while(std::getline(f, line))
		{
			if(!line.empty() && line.back() == '\r') line.pop_back();
			size_t eq = line.find('=');
			if(eq == std::string::npos) continue;
			std::string k = line.substr(0, eq);
			std::string v = line.substr(eq + 1);
			if(k == "folder") folders.push_back(v);
			else if(k == "downloads") downloads = (v == "1");
			else if(k == "bios") bios = v;
		}
	}

	bool Library::saveSettings() const
	{
		std::ofstream f(fs::path(dataDir) / INI_NAME, std::ios::trunc);
		if(!f) return false;
		for(const std::string& folder : folders) f << "folder=" << folder << "\n";
		f << "downloads=" << (downloads ? "1" : "0") << "\n";
		f << "bios=" << bios << "\n";
		return (bool)f;
	}

	void Library::loadState()
	{
		std::ifstream f(fs::path(dataDir) / STATE_NAME);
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
		std::ofstream f(fs::path(dataDir) / STATE_NAME, std::ios::trunc);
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
			std::ifstream f(fs::path(dataDir) / CACHE_NAME);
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
						CacheEntry e;
						e.size = std::stoull(fields[1]);
						e.mtime = std::stoll(fields[2]);
						e.trackFile = fields[3];
						e.trackSize = std::stoull(fields[4]);
						e.trackMtime = std::stoll(fields[5]);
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

		for(const std::string& root : roots)
		{
			if(quit) break;
			std::error_code ec;
			fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
			if(ec) continue;
			fs::recursive_directory_iterator end;
			while(it != end)
			{
				if(quit) break;
				std::error_code fec;
				fs::file_status st = it->status(fec);
				if(!fec && fs::is_regular_file(st))
				{
					fs::path p = it->path();
					std::string normal = fs::absolute(p).lexically_normal().string();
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

					std::string ext = p.extension().string();
					for(char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					std::string stem = p.stem().string();
					std::string stemLower = stem;
					for(char& c : stemLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					std::string parent = p.parent_path().lexically_normal().string();

					if(ext == PICTURE_PNG || ext == PICTURE_JPG || ext == PICTURE_JPEG)
					{
						picturesBeside[{parent, stemLower}] = p.string();
						std::string parentName = p.parent_path().filename().string();
						std::string parentNameLower = parentName;
						for(char& c : parentNameLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
						if(parentNameLower == COVER_DIR_NAME)
							picturesCovers[stemLower] = p.string();
					}
					else if(ext == EXT_CUE)
						cues.push_back(p.string());
					else if(ext == EXT_ISO || ext == EXT_BIN || ext == EXT_IMG || ext == EXT_CHD)
						images.push_back(p.string());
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
			const std::string normal = fs::absolute(fs::path(path)).lexically_normal().string();
			CacheEntry entry{};
			bool known = false;
			auto it = cache.find(normal);
			auto lit = listing.find(normal);
			if(it != cache.end() && lit != listing.end() && lit->second.size == it->second.size && lit->second.mtime == it->second.mtime)
			{
				bool trackOk = true;
				if(!it->second.trackFile.empty() && it->second.trackFile != path)
				{
					auto tit = listing.find(fs::absolute(fs::path(it->second.trackFile)).lexically_normal().string());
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
					machine::DiscPeek peek = machine::peekDisc(path);
					opened += peek.filesOpened;
					entry.trackFile = peek.trackFile;
					entry.files = peek.files;
					auto tit = listing.find(fs::absolute(fs::path(peek.trackFile)).lexically_normal().string());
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
			for(const std::string& f : entry.files) referenced.insert(fs::absolute(fs::path(f)).lexically_normal().string());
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
			const fs::path discPath(path);
			std::string stemLower = discPath.stem().string();
			for(char& c : stemLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			auto pit = picturesBeside.find({discPath.parent_path().lexically_normal().string(), stemLower});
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
			d.frameExists = fs::exists(d.framePicture, ec);
			d.coverExists = fs::exists(d.coverPicture, ec);
			std::lock_guard<std::mutex> guard(lock);
			auto pos = std::upper_bound(found.begin(), found.end(), d, [](const Disc& a, const Disc& b)
				{ return a.title != b.title ? a.title < b.title : a.path < b.path; });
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
			if(referenced.count(fs::absolute(fs::path(img)).lexically_normal().string()) == 0) process(img);
		}

		// g. Write cache
		if(!quit)
		{
			std::string tmp = (fs::path(dataDir) / CACHE_NAME).string() + ".tmp";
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
				fs::rename(tmp, fs::path(dataDir) / CACHE_NAME, ec);
			}
		}
	}

	std::vector<Disc> Library::discs() const
	{
		std::lock_guard<std::mutex> guard(lock);
		return found;
	}
}
}
