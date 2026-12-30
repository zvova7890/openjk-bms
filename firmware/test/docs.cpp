/*
 * make docs: the model's settings table (model.h) into docs/settings.md,
 * between its markers. docs <settings.md>
 */

#include <stdio.h>

#include <fstream>
#include <sstream>
#include <string>

#include "settings.h"

static std::string table()
{
	std::ostringstream o;
	o << "From `firmware/models/" BMS_MODEL "/model.h`.\n\n"
	  << "| n | Setting | Unit | Min | Max | Also must be | This board |\n"
	  << "|---|---|---|---|---|---|---|\n";
	for (const setting::Def &d : setting::TABLE) {
		std::string n = std::to_string(d.n);
		if (d.count > 1)
			n += ".." + std::to_string(d.n + d.count - 1);
		std::string name = d.name;
		if (*d.doc)
			name += std::string(" (") + d.doc + ")";
		std::string rel;
		auto add = [&](const std::string &s) { rel += (rel.empty() ? "" : ", ") + s; };
		if (d.under >= 0)
			add("< " + std::to_string(d.under));
		if (d.over >= 0)
			add("> " + std::to_string(d.over));
		if (!d.app)
			add("not from the app");
		std::string cells[] = { n, name, d.unit, std::to_string(d.min), std::to_string(d.max), rel, d.board };
		o << "|";
		for (const std::string &c : cells)
			o << (c.empty() ? " |" : " " + c + " |");
		o << "\n";
	}
	return o.str();
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "docs <settings.md>\n");
		return 2;
	}
	std::ifstream in(argv[1]);
	std::stringstream ss;
	ss << in.rdbuf();
	std::string s = ss.str();
	const std::string start = "<!-- settings table -->\n", end = "<!-- end of settings table -->";
	size_t a = s.find("<!-- settings table");
	size_t b = s.find(end);
	if (a == std::string::npos || b == std::string::npos || b < a) {
		fprintf(stderr, "%s: no settings table markers\n", argv[1]);
		return 1;
	}
	std::string out = s.substr(0, a) + start + "\n" + table() + "\n" + s.substr(b);
	if (out != s) {
		std::ofstream(argv[1]) << out;
		printf("%s: settings table updated\n", argv[1]);
	}
	return 0;
}
