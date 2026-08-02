CXX      = g++
CXXFLAGS = -std=c++14

part1: http_server console.cgi

http_server: http_server.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ -lboost_system -lpthread

console.cgi: console.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ -lboost_system -lpthread

part2: cgi_server.exe

cgi_server.exe: cgi_server.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ -lws2_32 -lwsock32

clean: 
	rm -f http_server console.cgi cgi_server.exe

.PHONY: part1 part2 clean