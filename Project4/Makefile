CXX      = g++
CXXFLAGS = -std=c++14

.PHONY: all clean

all: socks_server pj4.cgi

socks_server: socks_server.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ -lboost_system -lpthread

pj4.cgi: console.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ -lboost_system -lpthread

clean: 
	rm -f socks_server pj4.cgi