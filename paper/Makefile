# Build the JouleSort paper: make -C paper
alphamps-joulesort.pdf: alphamps-joulesort.tex
	latexmk -pdf -interaction=nonstopmode -halt-on-error $<

clean:
	latexmk -C

.PHONY: clean
