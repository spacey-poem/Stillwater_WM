#!/usr/bin/env python3
"""Downloads ~2000 surgical PubMed abstracts (abstract text only, one per
paragraph) to data/pubmed-surgery.txt — ac-eval's medical clean-text set.
Used only to count false positives, never as a word source."""
import json, os, re, time, urllib.parse, urllib.request
import xml.etree.ElementTree as ET

EUTILS = 'https://eutils.ncbi.nlm.nih.gov/entrez/eutils/'
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'pubmed-surgery.txt')

def get(endpoint, **params):
    url = EUTILS + endpoint + '?' + urllib.parse.urlencode(params)
    with urllib.request.urlopen(url, timeout=60) as r:
        return r.read()

def main():
    if os.path.exists(OUT) and os.path.getsize(OUT) > 0:
        return
    ids = json.loads(get('esearch.fcgi', db='pubmed', retmode='json', retmax=2000, sort='pub_date',
                         term='"surgical procedures, operative"[MeSH Terms] AND hasabstract AND english[lang]'))
    ids = ids['esearchresult']['idlist']
    paragraphs = []
    for i in range(0, len(ids), 200):
        root = ET.fromstring(get('efetch.fcgi', db='pubmed', retmode='xml', id=','.join(ids[i:i + 200])))
        for abstract in root.iter('Abstract'):
            text = ' '.join(''.join(t.itertext()) for t in abstract.iter('AbstractText'))
            paragraphs.append(re.sub(r'\s+', ' ', text).strip())
        time.sleep(0.4)  # NCBI: max 3 requests/s without an API key
    with open(OUT + '.tmp', 'w') as f:
        f.write('\n\n'.join(p for p in paragraphs if p) + '\n')
    os.rename(OUT + '.tmp', OUT)
    print('pubmed-surgery.txt: %d abstracts' % len(paragraphs))

if __name__ == '__main__':
    main()
